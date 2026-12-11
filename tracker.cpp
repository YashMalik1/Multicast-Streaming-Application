#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <ctime>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "streaminfo.cpp"

#define masterClientPort 23008
#define masterServerPort 23007
#define BUFFER_SIZE 4096

std::vector<StreamInfo> streams;
std::mutex streams_mutex;
std::atomic<bool> trackerRunning(true);

static int createListener(int port)
{
  int socketFd = socket(AF_INET, SOCK_STREAM, 0);
  if (socketFd < 0)
  {
    perror("socket");
    return -1;
  }
  int reuse = 1;
  if (setsockopt(socketFd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0)
    perror("SO_REUSEADDR");

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = INADDR_ANY;
  if (bind(socketFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 ||
      listen(socketFd, 20) < 0)
  {
    perror("bind/listen");
    close(socketFd);
    return -1;
  }
  return socketFd;
}

static bool sendAll(int socketFd, const std::string &message)
{
  size_t sent = 0;
  while (sent < message.size())
  {
    ssize_t result = send(socketFd, message.data() + sent, message.size() - sent, 0);
    if (result <= 0)
      return false;
    sent += static_cast<size_t>(result);
  }
  return true;
}

static void removeViewerFromAll(const std::string &viewer)
{
  std::lock_guard<std::mutex> lock(streams_mutex);
  for (auto &stream : streams)
    stream.removeViewer(viewer.substr(0, viewer.find(':')),
                        std::stoi(viewer.substr(viewer.find(':') + 1)));
}

static void handleReceiver(int socketFd, const std::string &viewerIp, int viewerPort)
{
  timeval timeout{};
  timeout.tv_sec = 1;
  setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

  char buffer[BUFFER_SIZE];
  std::string pending;
  const std::string viewer = viewerIp + ":" + std::to_string(viewerPort);
  time_t lastListSent = 0;

  while (trackerRunning)
  {
    ssize_t received = recv(socketFd, buffer, sizeof(buffer), 0);
    if (received > 0)
    {
      pending.append(buffer, static_cast<size_t>(received));
      size_t newline;
      while ((newline = pending.find('\n')) != std::string::npos)
      {
        std::string line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        if (line.rfind("WATCH\t", 0) == 0)
        {
          std::string name = line.substr(6);
          std::lock_guard<std::mutex> lock(streams_mutex);
          for (auto &stream : streams)
          {
            if (stream.getName() == name)
              stream.addViewer(viewerIp, viewerPort);
          }
        }
        else if (line.rfind("LEAVE\t", 0) == 0)
        {
          std::string name = line.substr(6);
          std::lock_guard<std::mutex> lock(streams_mutex);
          for (auto &stream : streams)
          {
            if (stream.getName() == name)
              stream.removeViewer(viewerIp, viewerPort);
          }
        }
      }
    }
    else if (received == 0)
      break;
    else if (errno != EAGAIN && errno != EWOULDBLOCK)
      break;

    time_t now = time(NULL);
    if (now != lastListSent)
    {
      std::string list;
      {
        std::lock_guard<std::mutex> lock(streams_mutex);
        for (auto &stream : streams)
          if (stream.isAlive())
            list += stream.encode() + "\t";
      }
      list += "\n";
      if (!sendAll(socketFd, list))
        break;
      lastListSent = now;
    }
  }

  removeViewerFromAll(viewer);
  close(socketFd);
  std::cout << "Receiver disconnected: " << viewer << std::endl;
}

static void handleClients()
{
  int listener = createListener(masterClientPort);
  if (listener < 0)
    return;
  std::cout << "Receiver port " << masterClientPort << " listening" << std::endl;

  while (trackerRunning)
  {
    sockaddr_in peer{};
    socklen_t peerSize = sizeof(peer);
    int socketFd = accept(listener, reinterpret_cast<sockaddr *>(&peer), &peerSize);
    if (socketFd < 0)
      continue;
    const std::string ip = inet_ntoa(peer.sin_addr);
    int port = ntohs(peer.sin_port);
    std::thread receiverThread(handleReceiver, socketFd, ip, port);
    receiverThread.detach();
  }
  close(listener);
}

static void removeServer(const std::string &ip, int port)
{
  std::lock_guard<std::mutex> lock(streams_mutex);
  streams.erase(std::remove_if(streams.begin(), streams.end(),
                               [&ip, &port](const StreamInfo &stream) {
                                 return stream.getIpAddress() == ip &&
                                        stream.getPort() == port;
                               }),
                streams.end());
}

static void handleServerData(int socketFd, const std::string &ip, int port)
{
  timeval timeout{};
  timeout.tv_sec = 1;
  setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

  char buffer[BUFFER_SIZE];
  std::string pending;
  while (trackerRunning)
  {
    ssize_t received = recv(socketFd, buffer, sizeof(buffer), 0);
    if (received > 0)
    {
      pending.append(buffer, static_cast<size_t>(received));
      size_t newline;
      while ((newline = pending.find('\n')) != std::string::npos)
      {
        std::string line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        if (line == "heartbeat")
        {
          std::lock_guard<std::mutex> lock(streams_mutex);
          for (auto &stream : streams)
            if (stream.getIpAddress() == ip && stream.getPort() == port)
              stream.resetHeartbeat();
        }
        else
        {
          StreamInfo incoming(line);
          if (incoming.getName().empty())
            continue;
          std::lock_guard<std::mutex> lock(streams_mutex);
          bool found = false;
          for (auto &stream : streams)
          {
            if (stream.getName() == incoming.getName())
            {
              found = true;
              stream.setDescription(incoming.getDescription());
              stream.setStreamingIpAddress(incoming.getStreamingIpAddress());
              stream.setStreamingPort(incoming.getStreamingPort());
              stream.setIpAddress(ip);
              stream.setPort(port);
              stream.resetHeartbeat();
              break;
            }
          }
          if (!found)
          {
            incoming.setIpAddress(ip);
            incoming.setPort(port);
            streams.push_back(incoming);
          }
        }
      }
    }
    else if (received == 0)
      break;
    else if (errno != EAGAIN && errno != EWOULDBLOCK)
      break;
  }

  removeServer(ip, port);
  close(socketFd);
  std::cout << "Sender disconnected: " << ip << ":" << port << std::endl;
}

static void handleServers()
{
  int listener = createListener(masterServerPort);
  if (listener < 0)
    return;
  std::cout << "Sender port " << masterServerPort << " listening" << std::endl;
  while (trackerRunning)
  {
    sockaddr_in peer{};
    socklen_t peerSize = sizeof(peer);
    int socketFd = accept(listener, reinterpret_cast<sockaddr *>(&peer), &peerSize);
    if (socketFd < 0)
      continue;
    const std::string ip = inet_ntoa(peer.sin_addr);
    int port = ntohs(peer.sin_port);
    std::thread serverThread(handleServerData, socketFd, ip, port);
    serverThread.detach();
  }
  close(listener);
}

static void pruneStreams()
{
  while (trackerRunning)
  {
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::lock_guard<std::mutex> lock(streams_mutex);
    streams.erase(std::remove_if(streams.begin(), streams.end(),
                                 [](const StreamInfo &stream) {
                                   return !stream.isAlive();
                                 }),
                  streams.end());
  }
}

static void printTrackerHelp(const char *program)
{
  std::cout << "Usage: " << program << " [--help]\n"
               "Runs the tracker directory. Sender registration listens on TCP "
               "23007; receiver lists and watch/leave messages use TCP 23008.\n"
               "Commands while running:\n"
               "  help  Show this help\n"
               "  list  List live stations and viewer counts\n"
               "  exit  Stop the tracker\n"
               "Use --help or help to display this message."
            << std::endl;
}

int main(int argc, char *argv[])
{
  if (argc == 2 &&
      (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h" ||
       std::string(argv[1]) == "help"))
  {
    printTrackerHelp(argv[0]);
    return 0;
  }
  if (argc != 1)
  {
    printTrackerHelp(argv[0]);
    return 1;
  }

  std::thread clientThread(handleClients);
  std::thread serverThread(handleServers);
  std::thread cleanupThread(pruneStreams);

  std::cout << "Tracker is running" << std::endl;
  std::cout << "Sender port: " << masterServerPort << "; receiver port: " << masterClientPort << std::endl;
  std::cout << "Commands: help, list, exit" << std::endl;
  std::string input;
  while (std::getline(std::cin, input))
  {
    if (input == "exit")
      break;
    if (input == "help")
    {
      printTrackerHelp(argv[0]);
      continue;
    }
    if (input == "list")
    {
      std::lock_guard<std::mutex> lock(streams_mutex);
      std::cout << "Name\tDescription\tViewers\tStreamingIP:Port\tAlive" << std::endl;
      for (auto &stream : streams)
        std::cout << stream.getName() << "\t" << stream.getDescription() << "\t"
                  << stream.getNumOfViewers() << "\t"
                  << stream.getStreamingIpAddress() << ":" << stream.getStreamingPort()
                  << "\t" << (stream.isAlive() ? "true" : "false") << std::endl;
    }
    else if (!input.empty())
    {
      std::cout << "Unknown command: " << input << " (type 'help' for commands)"
                << std::endl;
    }
  }

  trackerRunning = false;
  clientThread.detach();
  serverThread.detach();
  cleanupThread.detach();
  return 0;
}
