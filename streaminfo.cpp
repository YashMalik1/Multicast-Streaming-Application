#pragma once

#include <iostream>
#include <string>
#include <vector>
#include <set>
#include <ctime>
#include <sstream>

class StreamInfo
{
private:
  std::string ipAddress;         // IP address of the stream server
  int port;                      // Port number of the stream server
  std::string name;              // Unique identifier for the stream/channel
  std::string description;       // Description or name for the stream
  std::set<std::string> viewers; // List of all viewers
  time_t lastHeartbeat;          // Last time the stream was updated
  std::string streamingIP;       // IP address of the actual streaming source
  int streamingPort;             // Port number on which the stream is being broadcasted

public:
  StreamInfo(const std::string &ip, int port, const std::string &name, const std::string &desc,
             const std::string &streamIP, int streamPort)
      : ipAddress(ip), port(port), name(name), description(desc), viewers({}), lastHeartbeat(time(NULL)),
        streamingIP(streamIP), streamingPort(streamPort) {}
  // Getters and Setters
  std::string getIpAddress() const { return ipAddress; }
  int getPort() const { return port; }
  std::string getName() const { return name; }
  std::string getDescription() const { return description; }
  int getNumOfViewers() const { return viewers.size(); }
  std::string getStreamingIpAddress() const { return streamingIP; }
  int getStreamingPort() const { return streamingPort; }

  void setStreamingIpAddress(const std::string &ip) { streamingIP = ip; }
  void setStreamingPort(int p) { streamingPort = p; }
  void setIpAddress(const std::string &ip) { ipAddress = ip; }
  void setPort(int p) { port = p; }

  void setDescription(const std::string &desc) { description = desc; }
  void addViewer(const std::string &ip, int port)
  {
    viewers.insert(ip + ":" + std::to_string(port));
  }
  void removeViewer(const std::string &ip, int port)
  {
    viewers.erase(ip + ":" + std::to_string(port));
  }

  bool isAlive() const
  {
    return (time(NULL) - lastHeartbeat) < 4;
  }

  void resetHeartbeat()
  {
    lastHeartbeat = time(NULL);
  }

  StreamInfo(const std::string &encoded)
  {
    ipAddress = "0.0.0.0";
    port = 0;
    name = "";
    description = "";
    streamingIP = "0.0.0.0";
    streamingPort = 0;
    viewers = {};
    lastHeartbeat = time(NULL);

    std::istringstream iss(encoded);
    std::string fields[6];
    int fieldCount = 0;
    while (fieldCount < 6 && iss >> fields[fieldCount])
      ++fieldCount;

    if (fieldCount == 6)
    {
      try
      {
        ipAddress = unescape(fields[0]);
        port = std::stoi(unescape(fields[1]));
        name = unescape(fields[2]);
        description = unescape(fields[3]);
        streamingIP = unescape(fields[4]);
        streamingPort = std::stoi(unescape(fields[5]));
        viewers = {};
        lastHeartbeat = time(NULL);
        return;
      }
      catch (const std::exception &)
      {
      }
    }

    try
    {
      size_t pos = 0;
      size_t divider = encoded.find(' ', pos);
      if (divider == std::string::npos) throw std::runtime_error("short legacy record");
      ipAddress = encoded.substr(pos, divider - pos);
      pos = divider + 1;

      divider = encoded.find(' ', pos);
      if (divider == std::string::npos) throw std::runtime_error("short legacy record");
      port = std::stoi(encoded.substr(pos, divider - pos));
      pos = divider + 1;

      divider = encoded.find(' ', pos);
      if (divider == std::string::npos) throw std::runtime_error("short legacy record");
      name = encoded.substr(pos, divider - pos);
      pos = divider + 1;

      divider = encoded.find(' ', pos);
      if (divider == std::string::npos) throw std::runtime_error("short legacy record");
      description = encoded.substr(pos, divider - pos);
      pos = divider + 1;

      divider = encoded.find(' ', pos);
      if (divider == std::string::npos) throw std::runtime_error("short legacy record");
      streamingIP = encoded.substr(pos, divider - pos);
      pos = divider + 1;

      streamingPort = std::stoi(encoded.substr(pos));
      viewers = {};
      lastHeartbeat = time(NULL);
    }
    catch (...)
    {
      ipAddress = "0.0.0.0";
      port = 0;
      name = "";
      description = "";
      streamingIP = "0.0.0.0";
      streamingPort = 0;
      viewers = {};
      lastHeartbeat = time(NULL);
    }
  }

  std::string encode() const
  {
    auto escape = [](const std::string &value) {
      const char hex[] = "0123456789ABCDEF";
      std::string out;
      for (unsigned char c : value)
      {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~')
          out += static_cast<char>(c);
        else
        {
          out += '%';
          out += hex[c >> 4];
          out += hex[c & 0x0f];
        }
      }
      return out;
    };
    return escape(ipAddress) + " " + escape(std::to_string(port)) + " " + escape(name) + " " +
           escape(description) + " " + escape(streamingIP) + " " +
           escape(std::to_string(streamingPort));
  }

  static std::string unescape(const std::string &encoded)
  {
    std::string out;
    for (size_t i = 0; i < encoded.size(); ++i)
    {
      if (encoded[i] == '%' && i + 2 < encoded.size())
      {
        auto hexValue = [](char c) {
          if (c >= '0' && c <= '9') return c - '0';
          if (c >= 'A' && c <= 'F') return c - 'A' + 10;
          if (c >= 'a' && c <= 'f') return c - 'a' + 10;
          return -1;
        };
        int high = hexValue(encoded[i + 1]);
        int low = hexValue(encoded[i + 2]);
        if (high >= 0 && low >= 0)
        {
          out += static_cast<char>((high << 4) | low);
          i += 2;
          continue;
        }
      }
      out += encoded[i];
    }
    return out;
  }
};