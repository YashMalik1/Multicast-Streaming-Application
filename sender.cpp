#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "streaminfo.cpp"

static std::atomic<bool> senderRunning(true);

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

static void handlerTracker(const std::string &trackerIp, int trackerPort,
                           StreamInfo stream)
{
  while (senderRunning)
  {
    int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if (socketFd < 0)
    {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }

    sockaddr_in trackerAddr{};
    trackerAddr.sin_family = AF_INET;
    trackerAddr.sin_port = htons(trackerPort);
    if (inet_pton(AF_INET, trackerIp.c_str(), &trackerAddr.sin_addr) <= 0)
    {
      close(socketFd);
      std::cerr << "Invalid tracker IP: " << trackerIp << std::endl;
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }

    if (connect(socketFd, reinterpret_cast<sockaddr *>(&trackerAddr), sizeof(trackerAddr)) < 0)
    {
      close(socketFd);
      std::cerr << "Tracker unavailable; retrying on " << trackerIp << ":" << trackerPort << std::endl;
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }

    if (!sendAll(socketFd, stream.encode() + "\n"))
    {
      close(socketFd);
      continue;
    }
    std::cout << "Registered station " << stream.getName()
              << " at " << stream.getStreamingIpAddress() << ":"
              << stream.getStreamingPort() << std::endl;

    while (senderRunning)
    {
      if (!sendAll(socketFd, "heartbeat\n"))
      {
        std::cerr << "Tracker connection lost; re-registering" << std::endl;
        break;
      }
      std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    close(socketFd);
  }
}

int main(int argc, char *argv[])
{
  if (argc != 8)
  {
    std::cerr << "Usage: " << argv[0]
              << " <tracker_ip> <tracker_port> <video_file> <name> "
                 "<description> <multicast_ip> <multicast_port>"
              << std::endl;
    return 1;
  }

  const std::string trackerIp = argv[1];
  int trackerPort = 0;
  try
  {
    trackerPort = std::stoi(argv[2]);
  }
  catch (...)
  {
    std::cerr << "Invalid tracker port" << std::endl;
    return 1;
  }
  const std::string videoFile = argv[3];
  const std::string name = argv[4];
  const std::string description = argv[5];
  const std::string multicastIp = argv[6];
  int multicastPort = 0;
  try
  {
    multicastPort = std::stoi(argv[7]);
  }
  catch (...)
  {
    std::cerr << "Invalid multicast port" << std::endl;
    return 1;
  }

  StreamInfo stream("0.0.0.0", 0, name, description, multicastIp, multicastPort);
  std::thread trackerThread(handlerTracker, trackerIp, trackerPort, stream);

  pid_t ffmpegPid = fork();
  if (ffmpegPid == 0)
  {
    const std::string url = "udp://" + multicastIp + ":" + std::to_string(multicastPort) +
                           "?pkt_size=1316&localaddr=127.0.0.1";
    execlp("ffmpeg", "ffmpeg", "-hide_banner", "-loglevel", "warning",
           "-re", "-i", videoFile.c_str(), "-map", "0:v:0", "-map", "0:a?",
           "-c:v", "copy", "-c:a", "copy", "-f", "mpegts", url.c_str(),
           static_cast<char *>(nullptr));
    std::cerr << "Unable to start ffmpeg: " << strerror(errno) << std::endl;
    _exit(127);
  }
  if (ffmpegPid < 0)
  {
    std::cerr << "Unable to fork ffmpeg" << std::endl;
    senderRunning = false;
    trackerThread.join();
    return 1;
  }

  int status = 0;
  waitpid(ffmpegPid, &status, 0);
  senderRunning = false;
  trackerThread.join();

  if (!WIFEXITED(status) || WEXITSTATUS(status) == 127)
  {
    std::cerr << "FFmpeg stream ended unexpectedly" << std::endl;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
