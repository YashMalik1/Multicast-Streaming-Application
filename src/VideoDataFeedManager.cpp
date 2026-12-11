#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <atomic>
#include <thread>

#include "../streaminfo.cpp"

class VideoDataFeedManager
{
public:
  static void start(std::shared_ptr<StreamInfo> stream);
  static void stop();

private:
  static void startDataFlow(std::shared_ptr<StreamInfo> stream);

  static std::mutex stateMutex;
  static std::atomic<bool> isPlaying;
  static std::thread playerThread;
  static pid_t playerPid;
  static int multicastSocket;
  static ip_mreq membership;
};

std::mutex VideoDataFeedManager::stateMutex;
std::atomic<bool> VideoDataFeedManager::isPlaying(false);
std::thread VideoDataFeedManager::playerThread;
pid_t VideoDataFeedManager::playerPid = -1;
int VideoDataFeedManager::multicastSocket = -1;
ip_mreq VideoDataFeedManager::membership{};

void VideoDataFeedManager::start(std::shared_ptr<StreamInfo> stream)
{
  stop();

  std::lock_guard<std::mutex> lock(stateMutex);
  isPlaying = true;
  playerPid = -1;
  playerThread = std::thread([stream]() {
    startDataFlow(stream);
  });
}

void VideoDataFeedManager::stop()
{
  isPlaying = false;

  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (playerPid > 0)
    {
      kill(playerPid, SIGTERM);
      playerPid = -1;
    }
    if (multicastSocket >= 0)
    {
      setsockopt(multicastSocket, IPPROTO_IP, IP_DROP_MEMBERSHIP,
                 &membership, sizeof(membership));
      close(multicastSocket);
      multicastSocket = -1;
    }
  }

  if (playerThread.joinable())
  {
    // The worker has socket receive timeouts, so it exits without GTK blocking.
    playerThread.join();
  }
}

void VideoDataFeedManager::startDataFlow(std::shared_ptr<StreamInfo> stream)
{
  int socketFd = socket(AF_INET, SOCK_DGRAM, 0);
  if (socketFd < 0)
  {
    perror("socket");
    isPlaying = false;
    return;
  }

  int reuse = 1;
  setsockopt(socketFd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  timeval timeout{};
  timeout.tv_sec = 0;
  timeout.tv_usec = 250000;
  setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

  sockaddr_in multicastAddr{};
  multicastAddr.sin_family = AF_INET;
  multicastAddr.sin_addr.s_addr = htonl(INADDR_ANY);
  multicastAddr.sin_port = htons(stream->getStreamingPort());
  if (bind(socketFd, reinterpret_cast<sockaddr *>(&multicastAddr),
           sizeof(multicastAddr)) < 0)
  {
    perror("bind");
    close(socketFd);
    isPlaying = false;
    return;
  }

  ip_mreq request{};
  if (inet_pton(AF_INET, stream->getStreamingIpAddress().c_str(),
                &request.imr_multiaddr) <= 0 ||
      inet_pton(AF_INET, "0.0.0.0", &request.imr_interface) <= 0)
  {
    std::cerr << "Invalid multicast address "
              << stream->getStreamingIpAddress() << std::endl;
    close(socketFd);
    isPlaying = false;
    return;
  }
  request.imr_interface.s_addr = htonl(INADDR_ANY);
  if (setsockopt(socketFd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                 &request, sizeof(request)) < 0)
  {
    perror("IP_ADD_MEMBERSHIP");
    close(socketFd);
    isPlaying = false;
    return;
  }

  {
    std::lock_guard<std::mutex> lock(stateMutex);
    multicastSocket = socketFd;
    membership = request;
  }

  pid_t pid = fork();
  if (pid == 0)
  {
    std::string url = "udp://" + stream->getStreamingIpAddress() + ":" +
                      std::to_string(stream->getStreamingPort()) +
                      "?fifo_size=1000000&overrun_nonfatal=1&localaddr=127.0.0.1";
    execlp("ffplay", "ffplay", "-hide_banner", "-loglevel", "warning",
           "-probesize", "32", "-analyzeduration", "0", "-i", url.c_str(),
           static_cast<char *>(nullptr));
    std::cerr << "Unable to start ffplay: " << strerror(errno) << std::endl;
    _exit(127);
  }

  if (pid > 0)
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    playerPid = pid;
  }
  else
  {
    std::cerr << "Unable to fork ffplay" << std::endl;
  }

  char buffer[65536];
  while (isPlaying)
  {
    ssize_t bytes = recvfrom(socketFd, buffer, sizeof(buffer), 0, nullptr, nullptr);
    if (bytes < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
      break;
  }

  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (pid > 0 && playerPid == pid)
    {
      kill(pid, SIGTERM);
      playerPid = -1;
    }
    setsockopt(socketFd, IPPROTO_IP, IP_DROP_MEMBERSHIP,
               &request, sizeof(request));
    close(socketFd);
    if (multicastSocket == socketFd)
      multicastSocket = -1;
  }
}
