#include "network.hpp"
#include "log.hpp"
#include "auth.hpp"
#include "gui.hpp"
#include "video/video.hpp"
// // #include "video/video.hpp"

#include <cstdint>
#include <vector>
#include <zstd.h>
#include <openssl/evp.h>

namespace {

std::string base64Encode(const std::vector<uint8_t> &data) {
    if (data.empty()) {
        return {};
    }
    std::string out(4 * ((data.size() + 2) / 3), '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), data.data(), (int)data.size());
    if (n < 0) {
        return {};
    }
    out.resize((size_t)n);
    return out;
}

std::vector<uint8_t> base64Decode(const std::string &encoded) {
    if (encoded.empty()) {
        return {};
    }
    std::vector<uint8_t> out(3 * (encoded.size() / 4) + 3);
    const int n = EVP_DecodeBlock(out.data(), reinterpret_cast<const unsigned char *>(encoded.data()),
                                  (int)encoded.size());
    if (n < 0) {
        return {};
    }
    size_t padding = 0;
    if (encoded.size() >= 2 && encoded[encoded.size() - 1] == '=') padding++;
    if (encoded.size() >= 2 && encoded[encoded.size() - 2] == '=') padding++;
    out.resize((size_t)n - padding);
    return out;
}

std::vector<uint8_t> compressZstd(const std::string &data) {
    const size_t bound = ZSTD_compressBound(data.size());
    std::vector<uint8_t> out(bound);
    const size_t written = ZSTD_compress(out.data(), bound, data.data(), data.size(), 3);
    if (ZSTD_isError(written)) {
        return {};
    }
    out.resize(written);
    return out;
}

std::string decompressZstd(const std::vector<uint8_t> &data) {
    const unsigned long long size = ZSTD_getFrameContentSize(data.data(), data.size());
    if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN) {
        return {};
    }
    std::string out((size_t)size, '\0');
    const size_t written = ZSTD_decompress(out.data(), size, data.data(), data.size());
    if (ZSTD_isError(written)) {
        return {};
    }
    out.resize(written);
    return out;
}

} // namespace

enum class EventType {
    ServerInfo,
    Message,
    UserJoin,
    UserLeave,
    AdminResponse,
    HistoryResponse,
    EmoteListResponse,
    TypingIndicator,
    UserList,
    UserStatusChange,
    Unknown
};

EventType getEventType(const std::string &type) {
    if (type == "ServerInfo") return EventType::ServerInfo;
    if (type == "Message") return EventType::Message;
    if (type == "UserJoin") return EventType::UserJoin;
    if (type == "UserLeave") return EventType::UserLeave;
    if (type == "admin_response") return EventType::AdminResponse;
    if (type == "history_response") return EventType::HistoryResponse;
    if (type == "emote_list_response") return EventType::EmoteListResponse;
    if (type == "typing_indicator") return EventType::TypingIndicator;
    if (type == "user_list") return EventType::UserList;
    if (type == "user_status_change") return EventType::UserStatusChange;
    return EventType::Unknown;
}

Network::Network() {}

void Network::connectToServer(std::string &address, std::string &port) {
    if (connected) {
        logInfo("Network::connectToServer: Already connected");
        return;
    }

    // init openssl
    SSL_library_init();
    SSL_load_error_strings();
    OpenSSL_add_ssl_algorithms();

    // connect QUIC
    auto QUIC_CONNECTION = connectQUIC(address, port);
    if (!QUIC_CONNECTION) {
        logError("[QUIC_CONNECTION] {}", QUIC_CONNECTION.error());
    }
}

BIO *Network::create_socket_bio(const char *hostname, const char *port, int family, BIO_ADDR **peer_addr) {
    int sock = -1;
    BIO_ADDRINFO *res;
    const BIO_ADDRINFO *ai = NULL;
    BIO *bio;
    if (!BIO_lookup_ex(hostname, port, BIO_LOOKUP_CLIENT, family, SOCK_DGRAM, 0, &res))
        return NULL;
    for (ai = res; ai != NULL; ai = BIO_ADDRINFO_next(ai)) {
        sock = BIO_socket(BIO_ADDRINFO_family(ai), SOCK_DGRAM, 0, 0);
        if (sock == -1)
            continue;
        if (!BIO_connect(sock, BIO_ADDRINFO_address(ai), 0)) {
            BIO_closesocket(sock);
            sock = -1;
            continue;
        }
        if (!BIO_socket_nbio(sock, 1)) {
            BIO_closesocket(sock);
            sock = -1;
            continue;
        }
        break;
    }
    if (sock != -1) {
        *peer_addr = BIO_ADDR_dup(BIO_ADDRINFO_address(ai));
        if (*peer_addr == NULL) {
            BIO_closesocket(sock);
            return NULL;
        }
    }
    BIO_ADDRINFO_free(res);
    if (sock == -1)
        return NULL;
    bio = BIO_new(BIO_s_datagram());
    if (bio == NULL) {
        BIO_closesocket(sock);
        return NULL;
    }
    BIO_set_fd(bio, sock, BIO_CLOSE);
    return bio;
}

auto Network::connectQUIC(std::string &address, std::string &port) -> std::expected<void, std::string> {
    const SSL_METHOD *method = OSSL_QUIC_client_method();
    ctx = SSL_CTX_new(method);
    if (ctx == nullptr) {
        return std::unexpected("Failed to create the SSL_CTX");
    }
    ssl = SSL_new(ctx);
    if (ssl == nullptr) {
        return std::unexpected("Failed to create the SSL object");
    }
    SSL_set_incoming_stream_policy(ssl, SSL_INCOMING_STREAM_POLICY_ACCEPT, 0);
    BIO_ADDR *peer_addr = nullptr;
    bio = create_socket_bio(address.data(), port.data(), AF_INET, &peer_addr);
    if (!bio) {
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        return std::unexpected("Failed to create and connect BIO");
    }
    SSL_set_bio(ssl, bio, bio);
    unsigned char alpn[] = {5, 'j', 'a', 'k', 'k', 'i'};
    if (SSL_set_alpn_protos(ssl, alpn, sizeof(alpn)) != 0) {
        return std::unexpected("Failed to set the ALPN for the connection");
    }
    if (!SSL_set_default_stream_mode(ssl, SSL_DEFAULT_STREAM_MODE_NONE)) {
        return std::unexpected("Failed to set the default stream mode");
    }
    if (SSL_connect(ssl) < 1) {
        return std::unexpected("Failed to connect to the server");
    }
    connected = true;
    logInfo("Waiting for auth stream from server...");
    authStream = SSL_accept_stream(ssl, 0);
    if (!authStream) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        connected = false;
        return std::unexpected("Failed to accept auth stream from server");
    }
    logInfo("Auth stream accepted from server");

    eventStream = SSL_new_stream(ssl, 0);
    voiceStream = SSL_new_stream(ssl, 0);

    streamScreenshareSend = SSL_new_stream(ssl, SSL_STREAM_FLAG_UNI);
    streamScreenshareRecv = SSL_accept_stream(ssl, SSL_ACCEPT_STREAM_NO_BLOCK);

    logInfo("Starting authentication...");
    if (!performAuthentication()) {
        logError("Authentication failed");
        SSL_stream_conclude(authStream, 0);
        SSL_stream_conclude(voiceStream, 0);
        SSL_stream_conclude(eventStream, 0);
        SSL_free(authStream);
        SSL_free(voiceStream);
        SSL_free(eventStream);
        SSL_shutdown(ssl);
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        connected = false;
        return std::unexpected("Server rejected authentication");
    }
    logInfo("Authentication successful");

    sendMessage(eventStream);

    recvEventThread = std::jthread(&Network::receiveEventPackets, this);
    heartbeatThread = std::jthread(&Network::sendHeartbeat, this);

    return {};
}

void Network::sendMessage(SSL *stream) {
    const char *message = "hello\n";
    int ret = SSL_write(stream, message, strlen(message));
    if (ret <= 0) {
        logError("SSL_write failed");
    }
}

void Network::setAuthManager(Auth *auth) { authManager = auth; }

void Network::setGUI(GUI* g) { gui = g; }

void Network::setAudio(Audio *a) {audio = a; }

void Network::setVideo(Video *v) {video = v; }

// void Network::sendAdminMessage(const QString &requestType) {
//     if (!connected || !eventStream) {
//         std::cerr << "Cannot send admin message: not connected or no event stream\n";
//         return;
//     }
//     json adminRequest;
//     adminRequest["type"] = "admin_request";
//     QStringList requestParts = requestType.split(":");
//     QString request = requestParts[0];
//     adminRequest["request"] = request.toStdString();
//     if (requestParts.size() > 1) {
//         if (request == "approve_user") {
//             adminRequest["user_id"] = requestParts[1].toInt();
//         }
//     }
//     QString jsonString = QString::fromStdString(adminRequest.dump());
//     QByteArray messageBytes = jsonString.toUtf8();
//     messageBytes.append('\n');

//     std::cout << "Sending admin message: " << jsonString.toStdString() << std::endl;
//     int ret = SSL_write(eventStream, messageBytes.constData(), messageBytes.size());
//     if (ret <= 0) {
//         std::cerr << "Failed to send admin message" << std::endl;
//     }
// }

// void Network::requestUserList() {
//     if (!connected || !eventStream) {
//         std::cerr << "Cannot request user list: not connected or no event stream\n";
//         return;
//     }
//     json request;
//     request["type"] = "user_list_request";
//     QString jsonString = QString::fromStdString(request.dump());
//     QByteArray messageBytes = jsonString.toUtf8();
//     messageBytes.append('\n');

//     std::cout << "Requesting user list" << std::endl;
//     int ret = SSL_write(eventStream, messageBytes.constData(), messageBytes.size());
//     if (ret <= 0) {
//         std::cerr << "Failed to send user list request" << std::endl;
//     }
// }

void Network::handleEventMessage(std::string msg) {
    json j;
    try {
        j = json::parse(msg);
    } catch (const json::parse_error &e) {
        logError("JSON parse error: {}", e.what());
        return;
    }

    if (!j.contains("type") || !j["type"].is_string()) {
        logError("Invalid event (missing or non-string type)");
        return;
    }

    std::string typeStr = j["type"].get<std::string>();
    EventType type = getEventType(typeStr);

    switch (type) {
    case EventType::ServerInfo: {
        if (!j.contains("channels") || !j["channels"].is_array()) break;
        std::vector<Channel> chs;
        for (const auto &ch : j["channels"]) {
            if (!ch.is_string()) continue;
            Channel c;
            c.name = ch.get<std::string>();
            chs.push_back(std::move(c));
        }
        logInfo("Channels: {}", chs.size());
        if (gui) gui->onChannelsReceived(chs);
    } break;
    case EventType::UserJoin:
        if (j.contains("user") && j.contains("channel") && j["user"].is_string() && j["channel"].is_string()) {
            std::string user = j["user"].get<std::string>();
            std::string channel = j["channel"].get<std::string>();
            logInfo("User {} joined channel {}", user, channel);
            if (gui) gui->onUserJoinVoiceChannel(user, channel);
        }
        break;
    case EventType::UserLeave:
        if (j.contains("user") && j.contains("channel") && j["user"].is_string() && j["channel"].is_string()) {
            std::string user = j["user"].get<std::string>();
            std::string channel = j["channel"].get<std::string>();
            logInfo("User {} left channel {}", user, channel);
            if (gui) gui->onUserLeaveVoiceChannel(user, channel);
        }
        break;
    case EventType::AdminResponse:
        if (j.contains("request") && j.contains("data") && j["request"].is_string()) {
            std::string request = j["request"].get<std::string>();
            std::string jsonData = j["data"].dump();
            logInfo("Admin response for: {} - data length {}", request, jsonData.size());
        }
        break;
    case EventType::Message:
        if (j.contains("channel") && j.contains("user") && j.contains("content") && j["channel"].is_string() && j["user"].is_string() && j["content"].is_string()) {
            std::string channel = j["channel"].get<std::string>();
            std::string sender = j["user"].get<std::string>();
            std::string content = j["content"].get<std::string>();
            bool compressed = j.value("compressed", false);
            if (compressed) {
                const std::vector<uint8_t> decoded = base64Decode(content);
                const std::string decompressed = decompressZstd(decoded);
                if (!decompressed.empty()) {
                    content = decompressed;
                }
            }
            logInfo("Text message from {} in {} ({} bytes)", sender, channel, content.size());
            if (gui) gui->onTextMessage(channel, sender, content);
        }
        break;
    case EventType::HistoryResponse:
        if (j.contains("channel") && j.contains("messages") && j["channel"].is_string() && j["messages"].is_array()) {
            std::string channel = j["channel"].get<std::string>();
            std::vector<ChatMessage> messages;
            for (const auto &m : j["messages"]) {
                if (!m.is_object() || !m.contains("user") || !m.contains("content")) continue;
                if (!m["user"].is_string() || !m["content"].is_string()) continue;
                std::string sender = m["user"].get<std::string>();
                std::string content = m["content"].get<std::string>();
                if (m.value("compressed", false)) {
                    const std::vector<uint8_t> decoded = base64Decode(content);
                    const std::string decompressed = decompressZstd(decoded);
                    if (!decompressed.empty()) {
                        content = decompressed;
                    }
                }
                messages.push_back(ChatMessage{sender, content});
            }
            logInfo("History response for {}: {} messages", channel, messages.size());
            if (gui) gui->onHistoryReceived(channel, messages);
        }
        break;
    case EventType::EmoteListResponse:
        if (j.contains("emotes") && j["emotes"].is_array()) {
            std::vector<std::pair<std::string,std::string>> emotes;
            for (const auto &emote : j["emotes"]) {
                std::string name = emote.value("name", std::string());
                std::string data = emote.value("data", std::string());
                emotes.emplace_back(std::move(name), std::move(data));
            }
            logInfo("Emote list received: {} emotes", emotes.size());
        }
        break;
    case EventType::TypingIndicator:
        if (j.contains("channel") && j.contains("user") && j["channel"].is_string() && j["user"].is_string()) {
            std::string channel = j["channel"].get<std::string>();
            std::string user = j["user"].get<std::string>();
            logInfo("Typing indicator: {} by {}", channel, user);
        }
        break;
    case EventType::UserList: {
        std::vector<std::string> onlineUsers;
        std::vector<std::string> offlineUsers;
        if (j.contains("online") && j["online"].is_array()) {
            for (const auto &u : j["online"]) if (u.is_string()) onlineUsers.push_back(u.get<std::string>());
        }
        if (j.contains("offline") && j["offline"].is_array()) {
            for (const auto &u : j["offline"]) if (u.is_string()) offlineUsers.push_back(u.get<std::string>());
        }
        logInfo("User list received: {} online, {} offline", onlineUsers.size(), offlineUsers.size());
    } break;
    case EventType::UserStatusChange:
        if (j.contains("user") && j.contains("status") && j["user"].is_string() && j["status"].is_string()) {
            std::string user = j["user"].get<std::string>();
            std::string status = j["status"].get<std::string>();
            bool online = (status == "online");
            logInfo("User status change: {} -> {}", user, status);
        }
        break;
    default:
        logWarn("Unknown event type.");
        break;
    }
}

void Network::receiveEventPackets() {
    char buf[102400] = {};
    size_t readbytes;
    std::string accumBuffer;
    while (SSL_read_ex(eventStream, buf, sizeof(buf), &readbytes)) {
        accumBuffer.append(buf, readbytes);
        size_t pos;
        while ((pos = accumBuffer.find('\n')) != std::string::npos) {
            std::string msg = accumBuffer.substr(0, pos);
            accumBuffer.erase(0, pos + 1);
            if (!msg.empty()) {
                logInfo("Received message: {}", msg);
                handleEventMessage(msg);
            }
        }
        std::memset(buf, 0, readbytes);
    }
    logInfo("Stopping receiveEventPackets thread");
}

void Network::receiveVoicePackets() {
    char buf[102400] = {};
    size_t readbytes;
    std::vector<uint8_t> buffer; // Use vector for binary data

    while (SSL_read_ex(voiceStream, buf, sizeof(buf), &readbytes)) {
        logDebug("receiveVoicePackets rb: {}", readbytes);

        // Append new data to buffer
        buffer.insert(buffer.end(), buf, buf + readbytes);

        // Process all complete packets
        size_t offset = 0;
        while (offset + 4 <= buffer.size()) { // Need at least 4 bytes for packet size
            // Read packet size (first 4 bytes, little endian)
            uint32_t packetSize = static_cast<uint32_t>(buffer[offset]) | (static_cast<uint32_t>(buffer[offset + 1]) << 8) |
                                  (static_cast<uint32_t>(buffer[offset + 2]) << 16) | (static_cast<uint32_t>(buffer[offset + 3]) << 24);

            logDebug("Read packet size: {} bytes", packetSize);

            // Check if we have the complete packet
            if (offset + 4 + packetSize > buffer.size()) {
                logDebug("Incomplete packet, waiting for more data");
                break; // Wait for more data
            }

            // Extract packet data (skip the 4-byte size header)
            std::vector<uint8_t> packetData(buffer.begin() + offset + 4, buffer.begin() + offset + 4 + packetSize);

            // Convert to string to find the colon delimiter
            std::string packet(packetData.begin(), packetData.end());

            // Parse packet: "user1:payload"
            size_t colonPos = packet.find(':');
            if (colonPos != std::string::npos) {
                std::string userId = packet.substr(0, colonPos);

                // Extract binary payload (everything after colon)
                std::vector<uint8_t> payload(packetData.begin() + colonPos + 1, packetData.end());

                logDebug("Parsed voice packet - User: {}, Payload size: {} bytes", userId, payload.size());

                if (audio && !payload.empty()) {
                    audio->handleIncomingVoicePacket(userId, payload);
                }
            } else {
                logError("Invalid packet format - no colon delimiter found");
            }

            // Move to next packet
            offset += 4 + packetSize;
        }

        // Remove processed packets from buffer
        if (offset > 0) {
            buffer.erase(buffer.begin(), buffer.begin() + offset);
            logDebug("Removed {} bytes from buffer, {} bytes remaining", offset, buffer.size());
        }

        // Clear read buffer
        std::memset(buf, 0, sizeof(buf));
    }
    logInfo("Stopping receiveVoicePackets thread.");
}

// void Network::shutdown_ssl(SSL *ssl) {
//     if (!ssl) return;
//     int ret = 0;
//     do {
//         ret = SSL_shutdown(ssl);
//         if (ret < 0) {
//             std::cerr << "Error shutting down SSL: " << ret << std::endl;
//             ERR_print_errors_fp(stderr);
//             break;
//         }
//     } while (ret != 1);
// }

// void Network::disconnectQUIC() {
//     std::cout << "disconnectQUIC\n";
//     if (connected) {
//         if (streamScreenshareSend) {
//             SSL_stream_conclude(streamScreenshareSend, 0);
//             SSL_free(streamScreenshareSend);
//             streamScreenshareSend = nullptr;
//         }
//         if (streamScreenshareRecv) {
//             SSL_stream_conclude(streamScreenshareRecv, 0);
//             SSL_free(streamScreenshareRecv);
//             streamScreenshareRecv = nullptr;
//         }
//         SSL_stream_conclude(voiceStream, 0);
//         SSL_stream_conclude(eventStream, 0);
//         SSL_free(voiceStream);
//         SSL_free(eventStream);
//         shutdown_ssl(ssl);
//         SSL_free(ssl);
//         SSL_CTX_free(ctx);
//         std::cout << "connected=false" << std::endl;
//         connected = false;
//         inVoiceChannel = false;
//     }
// }

// void Network::setVideoManager(Video* video) {
//     videoManager = video;
//     std::cout << "Video manager set for Network" << std::endl;
// }

void Network::sendVoicePackets(std::vector<uint8_t> encodedData) {
    int ret = SSL_write(voiceStream, encodedData.data(), encodedData.size());
    if (ret <= 0) {
        logError("SSL_write failed");
    }
}

void Network::sendScreensharePackets(std::vector<uint8_t> encodedData) {
    if (!streamScreenshareSend) {
        return;
    }

    int ret = SSL_write(streamScreenshareSend, encodedData.data(), encodedData.size());
    if (ret <= 0) {
        return;
    }
}

void Network::sendHeartbeat() {
    const char *message = "hb\n";
    while (true) {
        size_t written = 0;
        int result = SSL_write_ex(eventStream, message, strlen(message), &written);
        if (!result) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }
}

void Network::joinVoiceChannel(const std::string& channelName) {
    // send channel name to voice stream
    const char *message = channelName.c_str();
    size_t written = 0;
    int result = SSL_write_ex(voiceStream, message, strlen(message), &written);
    if (!result) {
        logError("Failed to send channel name to voice stream");
    } else {
        logInfo("Sent voice channel join request: {}", channelName);
    }

    char confirmBuf[1024] = {};
    size_t confirmReadBytes = 0;
    logInfo("Waiting for voice channel join confirmation...");

    int confirmResult = SSL_read_ex(voiceStream, confirmBuf, sizeof(confirmBuf), &confirmReadBytes);
    if (confirmResult && confirmReadBytes >= 2) {
        bool isOk = (confirmBuf[0] == 'o' && confirmBuf[1] == 'k');
        if (isOk) {
            logInfo("Successfully joined voice channel: {}", channelName);

            inVoiceChannel = true;

            // Initialize record and playback loops
            audio->startAudioThread();

            // Start receiving voice packets
            recvVoiceThread = std::jthread(&Network::receiveVoicePackets, this);
        } else {
            logWarn("Voice channel join rejected (did not receive leading 'ok')");
        }
    } else {
        logError("Failed to read confirmation from voice stream");
    }
}

void Network::leaveVoiceChannel() {
    if (!connected || !inVoiceChannel) {
        logInfo("Not in a voice channel, nothing to leave");
        return;
    }

    json event;
    event["type"] = "leaveVoice";
    std::string eventStr = event.dump() + "\n";

    size_t written = 0;
    int result = SSL_write_ex(eventStream, eventStr.c_str(), eventStr.length(), &written);
    if (!result) {
        logError("Failed to send leaveVoice event");
    } else {
        logInfo("Sent leaveVoice event");
    }

    if (audio) {
        audio->stopAudio();
    }

    inVoiceChannel = false;
}

void Network::joinScreenShare(std::string userName) {
    logInfo("Joining screenshare from user: {}", userName);
    
    json event;
    event["type"] = "joinScreenshare";
    event["user"] = userName.data();
    std::string eventStr = event.dump() + "\n";
    
    size_t written = 0;
    int result = SSL_write_ex(eventStream, eventStr.c_str(), eventStr.length(), &written);
    if (!result) {
        logError("Failed to send joinScreenshare event");
        return;
    }
    
    logInfo("Sent joinScreenshare event for user: {}", userName);
    
    recvScreenshareThread = std::jthread(&Network::receiveScreensharePackets, this);
}

void Network::sendTextMessage(const std::string& channel, const std::string& content) {
    if (content.empty()) {
        return;
    }
    if (!connected || !eventStream) {
        logInfo("Not connected, cannot send text message");
        return;
    }

    json j;
    j["type"] = "Message";
    j["channel"] = channel;

    const std::vector<uint8_t> compressed = compressZstd(content);
    if (compressed.empty()) {
        j["content"] = content;
        j["compressed"] = false;
    } else {
        j["content"] = base64Encode(compressed);
        j["compressed"] = true;
    }

    const std::string message = j.dump() + "\n";
    size_t written = 0;
    if (!SSL_write_ex(eventStream, message.data(), message.size(), &written)) {
        logError("Failed to send text message");
    }
}

void Network::requestChannelHistory(const std::string& channel, int limit) {
    if (!connected || !eventStream) {
        logInfo("Not connected, cannot request channel history");
        return;
    }

    json j;
    j["type"] = "history_request";
    j["channel"] = channel;
    j["limit"] = limit;
    j["before"] = 0;

    const std::string message = j.dump() + "\n";
    size_t written = 0;
    if (!SSL_write_ex(eventStream, message.data(), message.size(), &written)) {
        logError("Failed to request channel history");
    }
}

void Network::receiveScreensharePackets() {
    logInfo("Starting screenshare receive thread");
    
    if (!streamScreenshareRecv) {
        logInfo("Waiting for incoming screenshare stream...");
        streamScreenshareRecv = SSL_accept_stream(ssl, 0);
        if (!streamScreenshareRecv) {
            logError("Failed to accept screenshare stream");
            return;
        }
        logInfo("Accepted screenshare stream");
    }
    
    char buf[102400] = {};
    size_t readbytes;
    std::vector<uint8_t> buffer;
    
    while (SSL_read_ex(streamScreenshareRecv, buf, sizeof(buf), &readbytes)) {
        logDebug("Received screenshare packet: {} bytes", readbytes);
        
        buffer.insert(buffer.end(), buf, buf + readbytes);
        
        size_t offset = 0;
        while (offset + 4 <= buffer.size()) {
            uint32_t packetSize = 
                static_cast<uint32_t>(buffer[offset]) |
                (static_cast<uint32_t>(buffer[offset + 1]) << 8) |
                (static_cast<uint32_t>(buffer[offset + 2]) << 16) |
                (static_cast<uint32_t>(buffer[offset + 3]) << 24);
            
            logDebug("Screenshare packet size: {} bytes", packetSize);
            
            if (offset + 4 + packetSize > buffer.size()) {
                logDebug("Incomplete screenshare packet, waiting for more data");
                break;
            }
            
            std::vector<uint8_t> packetData(
                buffer.begin() + offset + 4,
                buffer.begin() + offset + 4 + packetSize
            );

            if (video) {
                video->receiveEncodedPacket(std::move(packetData));
            }
            
            logDebug("Received complete screenshare frame: {} bytes", packetData.size());
            
            offset += 4 + packetSize;
        }
        
        if (offset > 0) {
            buffer.erase(buffer.begin(), buffer.begin() + offset);
        }
        
        std::memset(buf, 0, sizeof(buf));
    }
    
    logInfo("Stopping receiveScreensharePackets thread");
}

bool Network::performAuthentication() {
    if (!authStream) {
        logError("performAuthentication: no auth stream");
        return false;
    }

    char buf[8192] = {};
    size_t readbytes = 0;
    int r = SSL_read_ex(authStream, buf, sizeof(buf), &readbytes);
    if (r <= 0 || readbytes == 0) {
        logError("performAuthentication: failed to read challenge");
        return false;
    }

    std::string challengeStr(buf, readbytes);
    logInfo("Received auth challenge ({} bytes)", readbytes);

    auto bytesToHex = [](const std::vector<uint8_t> &bytes) {
        static const char hex[] = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size()*2);
        for (uint8_t b: bytes) {
            out.push_back(hex[b>>4]);
            out.push_back(hex[b&0xf]);
        }
        return out;
    };

    std::vector<uint8_t> challengeBytes;
    bool isHex = (challengeStr.size() % 2 == 0);
    for (char c : challengeStr) if (!isxdigit((unsigned char)c)) { isHex = false; break; }
    if (isHex) {
        challengeBytes.reserve(challengeStr.size()/2);
        for (size_t i=0;i<challengeStr.size();i+=2) {
            std::string byteStr = challengeStr.substr(i,2);
            uint8_t b = static_cast<uint8_t>(std::stoul(byteStr, nullptr, 16));
            challengeBytes.push_back(b);
        }
    } else {
        challengeBytes.assign(challengeStr.begin(), challengeStr.end());
    }

    if (authManager) {
        if (!authManager->loadOrGenerateKeys()) {
            logError("Auth manager failed to load/generate keys");
            return false;
        }

        std::vector<uint8_t> signature = authManager->signChallenge(challengeBytes);
        if (signature.empty()) {
            logError("Failed to sign challenge");
            return false;
        }

        std::string username = authManager->getUsername();
        std::string pubkeyHex = authManager->getPublicKeyHex();
        std::string sigHex = bytesToHex(signature);
        std::string response = username + ":" + pubkeyHex + ":" + sigHex;
        size_t written = 0;
        if (SSL_write_ex(authStream, response.c_str(), response.size(), &written) == 0) {
            logError("performAuthentication: failed to write signed response");
            return false;
        }
        logInfo("Sent signed auth response ({} bytes)", written);

        // read confirmation
        char confirmBuf[16] = {};
        size_t confirmRead = 0;
        if (SSL_read_ex(authStream, confirmBuf, sizeof(confirmBuf), &confirmRead) > 0 && confirmRead >= 2) {
            if (confirmRead >= 2 && confirmBuf[0] == 'o' && confirmBuf[1] == 'k') {
                logInfo("Authentication confirmed by server");
                return true;
            }
            logWarn("Authentication rejected by server");
            return false;
        }

        logError("No confirmation from server after auth");
        return false;
    }
    return true;
}