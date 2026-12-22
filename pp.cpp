#if defined(ESP_PLATFORM)
#include <cerrno>

#include "esp_log.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
using Socket = int;
using SocketLength = socklen_t;
constexpr Socket invalidSocket = -1;
void closeSocket(Socket fd) { close(fd); }

extern const char shareHtmlStart[] asm("_binary_share_html_start");
extern const char shareHtmlEnd[] asm("_binary_share_html_end");
#elif defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
using SocketLength = int;
constexpr Socket invalidSocket = INVALID_SOCKET;
void closeSocket(Socket fd) { closesocket(fd); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
using SocketLength = socklen_t;
constexpr Socket invalidSocket = -1;
void closeSocket(Socket fd) { close(fd); }
#endif

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace std;

namespace {
constexpr int port = 10001;
constexpr size_t maxHeader = 8192;
constexpr size_t maxBody = 16384;
constexpr char hexDigits[] = "0123456789ABCDEF";

bool parseNumber(string_view text, size_t& value) {
  const auto end = text.data() + text.size();
  const auto result = from_chars(text.data(), end, value);
  return result.ec == errc{} && result.ptr == end;
}

void respond(Socket fd, string_view status, string_view body,
             string_view type = "text/plain; charset=utf-8", string_view location = {}) {
  string response = "HTTP/1.1 " + string(status) + "\r\nContent-Type: " + string(type) +
                    "\r\nCache-Control: no-store\r\nConnection: close\r\n";
  if (status != "204 No Content") response += "Content-Length: " + to_string(body.size()) + "\r\n";
  if (!location.empty()) response += "Location: " + string(location) + "\r\n";
  response += "\r\n";
  for (auto remaining : {string_view(response), body}) {
    while (!remaining.empty()) {
      const int sent = send(fd, remaining.data(), static_cast<int>(remaining.size()), 0);
      if (sent <= 0) {
        cerr << "Failed to send HTTP response\n";
        return;
      }
      remaining.remove_prefix(sent);
    }
  }
}

struct Request {
  string method, path, body;
  unordered_map<string, string> headers;
};

string_view readRequest(Socket fd, Request& request) {
  string data;
  char chunk[1024];
  size_t headerEnd;
  while ((headerEnd = data.find("\r\n\r\n")) == string::npos) {
    if (data.size() >= maxHeader) return "431 Request Header Fields Too Large";
    const int count = recv(fd, chunk, sizeof(chunk), 0);
    if (count <= 0) return "400 Bad Request";
    data.append(chunk, count);
  }
  if (headerEnd + 4 > maxHeader) return "431 Request Header Fields Too Large";

  istringstream headers(data.substr(0, headerEnd));
  string line, version, extra;
  getline(headers, line);
  istringstream start(line);
  if (!(start >> request.method >> request.path >> version) || start >> extra ||
      (version != "HTTP/1.0" && version != "HTTP/1.1")) return "400 Bad Request";

  while (getline(headers, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto colon = line.find(':');
    if (colon == 0 || colon == string::npos) return "400 Bad Request";
    string key = line.substr(0, colon);
    for (char& c : key) {
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
        return "400 Bad Request";
    }
    const auto first = line.find_first_not_of(" \t", colon + 1);
    const auto last = line.find_last_not_of(" \t");
    string value = first == string::npos ? "" : line.substr(first, last - first + 1);
    if (!request.headers.emplace(key, value).second &&
        (key == "content-length" || key == "content-type" || key == "x-lan-share" || key == "x-lan-rtc"))
      return "400 Bad Request";
  }

  if (request.headers.count("transfer-encoding")) return "400 Bad Request";
  size_t length = 0;
  const auto contentLength = request.headers.find("content-length");
  if (contentLength != request.headers.end() && !parseNumber(contentLength->second, length))
    return "400 Bad Request";
  if (length > maxBody) return "413 Payload Too Large";
  const size_t bodyStart = headerEnd + 4;
  while (data.size() - bodyStart < length) {
    const int count = recv(fd, chunk, sizeof(chunk), 0);
    if (count <= 0) return "400 Bad Request";
    data.append(chunk, count);
  }
  request.body = data.substr(bodyStart, length);
  return {};
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool decodeFormValue(string_view value, string& decoded) {
  for (size_t i = 0; i < value.size(); ++i) {
    char c = value[i];
    if (c == '%') {
      if (value.size() - i < 3) return false;
      const int high = hexValue(value[i + 1]), low = hexValue(value[i + 2]);
      if (high < 0 || low < 0) return false;
      c = static_cast<char>(high * 16 + low);
      i += 2;
    } else if (c == '+') {
      c = ' ';
    }
    decoded += c;
  }
  return true;
}

bool validText(string_view text, size_t limit) {
  if (text.empty() || text.size() > limit || text.find_first_not_of(' ') == string_view::npos)
    return false;
  // Reject malformed UTF-8 and ASCII controls before storing text for the JSON response.
  for (size_t i = 0; i < text.size();) {
    const unsigned char first = text[i++];
    if (first < 0x20 || first == 0x7f) return false;
    if (first < 0x80) continue;
    if (first < 0xc2 || first > 0xf4) return false;
    const size_t count = first < 0xe0 ? 1 : first < 0xf0 ? 2
                                                         : 3;
    if (text.size() - i < count) return false;
    const unsigned char second = text[i];
    if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second > 0x9f) ||
        (first == 0xf0 && second < 0x90) || (first == 0xf4 && second > 0x8f)) return false;
    for (size_t j = 0; j < count; ++j) {
      if ((static_cast<unsigned char>(text[i++]) & 0xc0) != 0x80) return false;
    }
  }
  return true;
}

bool lanAddress(const in_addr& address) {
  const auto value = ntohl(address.s_addr);
  return (value >> 24) == 10 || (value >> 24) == 127 ||
         (value >> 20) == 0xac1 || (value >> 16) == 0xc0a8 || (value >> 16) == 0xa9fe;
}

string jsonString(string_view text) {
  string result = "\"";
  for (unsigned char c : text) {
    if (c < 0x20) {
      result += "\\u00";
      result += hexDigits[c >> 4];
      result += hexDigits[c & 15];
    } else {
      if (c == '"' || c == '\\') result += '\\';
      result += static_cast<char>(c);
    }
  }
  return result + '"';
}

string urlEncode(string_view text) {
  string result;
  for (unsigned char c : text) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      result += static_cast<char>(c);
    } else {
      result += '%';
      result += hexDigits[c >> 4];
      result += hexDigits[c & 15];
    }
  }
  return result;
}

struct SharedFile {
  size_t id;
  string name, date, hostKey;
  bool isText;
};

struct Device {
  string ip, name;
  vector<SharedFile> files;
};

bool validKey(string_view key) {
  return key.size() == 32 && key.find_first_not_of("0123456789abcdef") == string_view::npos;
}

bool validSdp(string_view body) {
  return body.starts_with("v=0\r\n") && all_of(body.begin(), body.end(), [](unsigned char c) {
           return (c >= 0x20 && c <= 0x7e) || c == '\r' || c == '\n' || c == '\t';
         });
}

using Clock = chrono::steady_clock;

struct Signal {
  size_t fileId;
  string hostKey, requesterKey, offer, answer;
  Clock::time_point created;
  bool claimed = false;
};

struct SignalReply {
  string_view status;
  string body;
  string_view type = "text/plain; charset=utf-8";
};

class Catalog {
  mutex mtx;
  vector<Device> devices;
  size_t totalFiles = 0;
  size_t nextSession = 1;
  unordered_map<size_t, Signal> signals;

 public:
  void add(Socket fd, const Request& request, const in_addr& sourceAddress) {
    const auto type = request.headers.find("content-type");
    if (type == request.headers.end() ||
        (type->second != "application/x-www-form-urlencoded" &&
         type->second != "application/x-www-form-urlencoded;charset=UTF-8")) {
      respond(fd, "415 Unsupported Media Type", "Use application/x-www-form-urlencoded.");
      return;
    }
    // Require a non-simple header so other browser origins cannot post a registration.
    const auto share = request.headers.find("x-lan-share");
    if (share == request.headers.end() || share->second != "register") {
      respond(fd, "400 Bad Request", "Missing X-LAN-Share: register header.");
      return;
    }

    unordered_map<string, string> fields;
    string_view form = request.body;
    while (!form.empty()) {
      const auto amp = form.find('&');
      const auto field = form.substr(0, amp);
      const auto eq = field.find('=');
      string key, value;
      if (eq == string_view::npos || !decodeFormValue(field.substr(0, eq), key) ||
          !decodeFormValue(field.substr(eq + 1), value) ||
          !fields.emplace(key, value).second) {
        respond(fd, "400 Bad Request", "Invalid registration form.");
        return;
      }
      if (amp == string_view::npos) break;
      form.remove_prefix(amp + 1);
    }
    const auto nameField = fields.find("deviceName");
    const auto fileField = fields.find("filename");
    const auto hostField = fields.find("hostKey");
    const auto kindField = fields.find("kind");
    const bool isText = kindField != fields.end();
    const size_t expectedFields = 2 + (hostField != fields.end()) + isText;
    if (fields.size() != expectedFields ||
        nameField == fields.end() || fileField == fields.end() ||
        (isText && (kindField->second != "text" || hostField == fields.end())) ||
        (hostField != fields.end() && !validKey(hostField->second))) {
      respond(fd, "400 Bad Request", "Expected deviceName and filename; kind=text requires a valid hostKey.");
      return;
    }
    const string& name = nameField->second;
    const string& filename = fileField->second;
    const string hostKey = hostField == fields.end() ? "" : hostField->second;
    if (!validText(name, 128) || !validText(filename, 255) || filename == "." || filename == ".." ||
        filename.find_first_of("/\\") != string::npos) {
      respond(fd, "400 Bad Request", "Expected a device name and a filename without a path.");
      return;
    }
    if (!lanAddress(sourceAddress)) {
      respond(fd, "403 Forbidden", "Registrations must come from a local IPv4 address.");
      return;
    }
    char ip[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &sourceAddress, ip, sizeof(ip))) {
      cerr << "Could not format the registering client's IPv4 address\n";
      respond(fd, "500 Internal Server Error", "Could not determine the hosting address.");
      return;
    }

    const time_t now = time(nullptr);
    tm utc{};
#ifdef _WIN32
    const bool hasTime = gmtime_s(&utc, &now) == 0;
#else
    const bool hasTime = gmtime_r(&now, &utc) != nullptr;
#endif
    char date[21];
    if (!hasTime || !strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", &utc)) {
      cerr << "Could not format registration time\n";
      respond(fd, "500 Internal Server Error", "Could not timestamp the registration.");
      return;
    }

    bool created = false;
    size_t id = 0;
    {
      lock_guard<mutex> lock(mtx);
      Device* device = nullptr;
      for (auto& entry : devices) {
        if (entry.ip == ip && entry.name == name) {
          device = &entry;
          break;
        }
      }
      if (!device) {
        devices.push_back({ip, name, {}});
        device = &devices.back();
      }
      for (auto& file : device->files) {
        if (!isText && !file.isText && file.name == filename) {
          file.date = date;
          file.hostKey = hostKey;
          id = file.id;
          break;
        }
      }
      if (!id) {
        id = totalFiles + 1;
        device->files.push_back({id, filename, date, hostKey, isText});
        totalFiles = id;
        created = true;
      }
    }
    respond(fd, created ? "201 Created" : "200 OK", "{\"id\":" + to_string(id) + "}", "application/json");
  }

  string listing() {
    lock_guard<mutex> lock(mtx);
    string body = "{\"totalFiles\":" + to_string(totalFiles) + ",\"devices\":[";
    for (const auto& device : devices) {
      if (&device != &devices.front()) body += ',';
      body += "{\"name\":" + jsonString(device.name) + ",\"files\":[";
      for (const auto& file : device.files) {
        if (&file != &device.files.front()) body += ',';
        body += "{\"id\":" + to_string(file.id) + ",\"name\":" + jsonString(file.name) +
                ",\"date\":" + jsonString(file.date) +
                ",\"transport\":\"" + (file.hostKey.empty() ? "http" : "webrtc") + '"';
        if (file.isText) body += ",\"kind\":\"text\"";
        body += '}';
      }
      body += "]}";
    }
    return body + "]}";
  }

  string downloadUrl(size_t id) {
    lock_guard<mutex> lock(mtx);
    for (const auto& device : devices) {
      for (const auto& file : device.files) {
        if (file.id == id && file.hostKey.empty())
          return "http://" + device.ip + ":8765/download?path=" + urlEncode(file.name);
      }
    }
    return {};
  }

  SignalReply signalRequest(const Request& request, string_view path) {
    const auto token = request.headers.find("x-lan-rtc");
    if (token == request.headers.end() || !validKey(token->second))
      return {"400 Bad Request", "Missing or malformed signaling key."};
    const string& key = token->second;
    const bool post = request.method == "POST";
    if (!post && request.method != "GET") return {"405 Method Not Allowed", "Use GET or POST."};
    if (post && !validSdp(request.body))
      return {"400 Bad Request", "Invalid session description."};

    lock_guard<mutex> lock(mtx);
    const auto now = Clock::now();
    erase_if(signals, [now](const auto& entry) { return now - entry.second.created > chrono::minutes(2); });
    size_t id = 0;
    if (post && path.starts_with("offer/") && parseNumber(path.substr(6), id)) {
      for (const auto& device : devices) {
        for (const auto& file : device.files) {
          if (file.id != id || file.hostKey.empty()) continue;
          if (signals.size() >= 128) return {"503 Service Unavailable", "Too many pending downloads."};
          const size_t session = nextSession++;
          signals.emplace(session, Signal{id, file.hostKey, key, request.body, "", now});
          return {"201 Created", to_string(session)};
        }
      }
    } else if (!post && path == "next") {
      for (auto& [session, pending] : signals) {
        if (pending.hostKey != key || pending.claimed) continue;
        pending.claimed = true;
        return {"200 OK", "{\"session\":" + to_string(session) + ",\"fileId\":" + to_string(pending.fileId) + ",\"sdp\":" + jsonString(pending.offer) + '}', "application/json"};
      }
      return {"204 No Content", ""};
    } else if (path.starts_with("answer/") && parseNumber(path.substr(7), id)) {
      const auto pending = signals.find(id);
      if (pending != signals.end()) {
        auto& signal = pending->second;
        if (post && signal.hostKey == key && signal.claimed && signal.answer.empty()) {
          signal.answer = request.body;
          signal.offer.clear();
          return {"204 No Content", ""};
        }
        if (!post && signal.requesterKey == key) {
          if (signal.answer.empty()) return {"204 No Content", ""};
          string answer = move(signal.answer);
          signals.erase(pending);
          return {"200 OK", move(answer)};
        }
      }
    }
    return {"404 Not Found", "Signaling session or browser-hosted file not found."};
  }
};

void serve(Socket fd, Catalog& catalog, const in_addr& sourceAddress) {
  Request request;
  const auto error = readRequest(fd, request);
  if (!error.empty()) {
    respond(fd, error, error);
    return;
  }

  const string_view path = request.path;
  constexpr string_view downloadPrefix = "/api/download/";
  constexpr string_view rtcPrefix = "/api/rtc/";
  if (path == "/api/devices/" || path == "/api/devices") {
    if (request.method == "GET")
      respond(fd, "200 OK", catalog.listing(), "application/json");
    else if (request.method == "POST")
      catalog.add(fd, request, sourceAddress);
    else
      respond(fd, "405 Method Not Allowed", "Use GET or POST.");
  } else if (path.starts_with(rtcPrefix)) {
    const auto reply = catalog.signalRequest(request, path.substr(rtcPrefix.size()));
    respond(fd, reply.status, reply.body, reply.type);
  } else if (path.starts_with(downloadPrefix) && request.method == "GET") {
    size_t id = 0;
    const string url = parseNumber(path.substr(downloadPrefix.size()), id) ? catalog.downloadUrl(id) : "";
    if (url.empty())
      respond(fd, "404 Not Found", "Shared file not found.");
    else
      respond(fd, "302 Found", "", "text/plain", url);
  } else if (path == "/" && request.method == "GET") {
#ifdef ESP_PLATFORM
    const string_view body(shareHtmlStart, shareHtmlEnd - shareHtmlStart);
#else
    ifstream page("share.html", ios::binary);
    if (!page) {
      cerr << "Could not open share.html\n";
      respond(fd, "500 Internal Server Error", "Could not open the sharing page.");
      return;
    }
    const string body((istreambuf_iterator<char>(page)), istreambuf_iterator<char>());
#endif
    respond(fd, "200 OK", body, "text/html; charset=utf-8");
  } else {
    respond(fd, "404 Not Found", "Not found.");
  }
}
}  // namespace

#ifdef ESP_PLATFORM
extern "C" int lan_share_run(wifi_ps_type_t idleMode) {
  constexpr auto idleAfter = chrono::minutes(5);
  constexpr int backlog = 4;
  const timeval timeout{5, 0};
#else
int main() {
  constexpr int backlog = SOMAXCONN;
#ifdef _WIN32
  WSADATA winsock{};
  if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
    cerr << "Could not initialize Winsock\n";
    return 1;
  }
  const DWORD timeout = 5000;
#else
  signal(SIGPIPE, SIG_IGN);
  const timeval timeout{5, 0};
#endif
#endif
  const Socket server = socket(AF_INET, SOCK_STREAM, 0);
  if (server == invalidSocket) {
    cerr << "Could not create server socket\n";
    return 1;
  }
#if !defined(_WIN32) && !defined(ESP_PLATFORM)
  const int reuse = 1;
  if (setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) != 0)
    cerr << "Could not enable address reuse\n";
#endif

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(port);
  if (bind(server, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(server, backlog) != 0) {
    cerr << "Could not listen on port " << port << '\n';
    closeSocket(server);
    return 1;
  }

  Catalog catalog;
#ifdef ESP_PLATFORM
  auto lastConnection = Clock::now();
  bool sleeping = false;
#else
  atomic<int> active = 0;
#endif
  cout << "LAN Share listening on port " << port << endl;
  while (true) {
#ifdef ESP_PLATFORM
    if (idleMode != WIFI_PS_NONE && !sleeping) {
      const auto remaining = chrono::ceil<chrono::microseconds>(
          max(Clock::duration::zero(), lastConnection + idleAfter - Clock::now()));
      const auto seconds = chrono::duration_cast<chrono::seconds>(remaining);
      timeval wait{static_cast<decltype(timeval::tv_sec)>(seconds.count()),
                   static_cast<decltype(timeval::tv_usec)>((remaining - seconds).count())};
      fd_set readable;
      FD_ZERO(&readable);
      FD_SET(server, &readable);
      const int ready = select(server + 1, &readable, nullptr, nullptr, &wait);
      if (ready < 0) {
        if (errno == EINTR) continue;
        ESP_LOGE("lan_share", "select failed: errno %d", errno);
        break;
      }
      if (ready == 0) {
        if (Clock::now() - lastConnection < idleAfter) continue;
        ESP_ERROR_CHECK(esp_wifi_set_ps(idleMode));
        sleeping = true;
        ESP_LOGI("lan_share", "Wi-Fi modem sleep enabled after 5 minutes idle");
        continue;
      }
    }
#endif
    sockaddr_in peer{};
    SocketLength peerLength = sizeof(peer);
    const Socket fd = accept(server, reinterpret_cast<sockaddr*>(&peer), &peerLength);
    if (fd == invalidSocket) {
#ifdef ESP_PLATFORM
      if (errno == EINTR || errno == ECONNABORTED) continue;
      ESP_LOGE("lan_share", "accept failed: errno %d", errno);
      break;
#else
      cerr << "Could not accept connection\n";
      continue;
#endif
    }
#ifdef ESP_PLATFORM
    lastConnection = Clock::now();
    if (sleeping) {
      ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
      sleeping = false;
      ESP_LOGI("lan_share", "Wi-Fi active on incoming connection");
    }
#endif
    const auto* option = reinterpret_cast<const char*>(&timeout);
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, option, sizeof(timeout)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, option, sizeof(timeout)) != 0) {
      cerr << "Could not set connection timeouts\n";
      closeSocket(fd);
      continue;
    }
#ifdef ESP_PLATFORM
    serve(fd, catalog, peer.sin_addr);
    closeSocket(fd);
#else
    if (active >= 32) {
      closeSocket(fd);
      continue;
    }
    ++active;
    thread([fd, sourceAddress = peer.sin_addr, &catalog, &active] {
      serve(fd, catalog, sourceAddress);
      closeSocket(fd);
      --active;
    }).detach();
#endif
  }
#ifdef ESP_PLATFORM
  closeSocket(server);
  return 1;
#endif
}
