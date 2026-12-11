#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <spawn.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "streaminfo.cpp"

extern char **environ;

static std::atomic<bool> senderRunning(true);
static volatile sig_atomic_t senderSignal = 0;
static volatile sig_atomic_t ffmpegChildPid = -1;

static void handleSenderSignal(int signalNumber)
{
  senderSignal = signalNumber;
  if (ffmpegChildPid > 0)
    kill(static_cast<pid_t>(ffmpegChildPid), signalNumber);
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

static void printSenderHelp(const char *program)
{
  std::cout << "Usage: " << program
            << " <tracker_ip> <tracker_port> <video_file> <name> "
               "<description> <multicast_ip> <multicast_port>\n"
               "Streams the video continuously as MPEG-TS over UDP multicast and "
               "registers it with the tracker.\n"
     "Quote names or descriptions containing spaces. The tracker's sender "
     "control port is 23007.\n"
               "Use --help or help to display this message."
            << std::endl;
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
  if (argc == 2 &&
      (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h" ||
       std::string(argv[1]) == "help"))
  {
    printSenderHelp(argv[0]);
    return 0;
  }

  if (argc != 8)
  {
    printSenderHelp(argv[0]);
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

  in_addr multicastAddress{};
  if (inet_pton(AF_INET, multicastIp.c_str(), &multicastAddress) != 1 ||
      !IN_MULTICAST(ntohl(multicastAddress.s_addr)) ||
      multicastPort < 1 || multicastPort > 65535)
  {
    std::cerr << "Invalid multicast endpoint: " << multicastIp << ":"
              << multicastPort << std::endl;
    return 1;
  }

  const std::string lockPath = "/tmp/multicast-stream-" + multicastIp + "-" +
                               std::to_string(multicastPort) + ".lock";
  int endpointLock = open(lockPath.c_str(), O_CREAT | O_RDWR, 0600);
  if (endpointLock < 0)
  {
    perror("Unable to open multicast endpoint lock");
    return 1;
  }
  // Keep this descriptor inherited by FFmpeg so an orphaned child retains the endpoint lock.
  if (flock(endpointLock, LOCK_EX | LOCK_NB) < 0)
  {
    if (errno == EWOULDBLOCK || errno == EAGAIN)
      std::cerr << "Another sender is already using " << multicastIp << ":"
                << multicastPort << " on this machine" << std::endl;
    else
      perror("Unable to lock multicast endpoint");
    close(endpointLock);
    return 1;
  }

  struct sigaction signalAction{};
  signalAction.sa_handler = handleSenderSignal;
  sigemptyset(&signalAction.sa_mask);
  if (sigaction(SIGINT, &signalAction, nullptr) < 0 ||
      sigaction(SIGTERM, &signalAction, nullptr) < 0)
  {
    perror("Unable to install sender shutdown handlers");
    close(endpointLock);
    return 1;
  }

  StreamInfo stream("0.0.0.0", 0, name, description, multicastIp, multicastPort);
  std::thread trackerThread(handlerTracker, trackerIp, trackerPort, stream);

  const std::string url = "udp://" + multicastIp + ":" + std::to_string(multicastPort) +
                          "?pkt_size=1316";
  std::vector<std::string> ffmpegArguments = {
      "ffmpeg", "-hide_banner", "-loglevel", "warning", "-re", "-i", videoFile,
      "-map", "0:v:0", "-map", "0:a:0?", "-c:v", "libx264", "-preset",
      "veryfast", "-tune", "zerolatency", "-g", "60", "-keyint_min", "1",
      "-sc_threshold", "0", "-force_key_frames", "expr:gte(t,n_forced*2)",
      "-c:a", "aac", "-b:a", "128k", "-mpegts_flags", "+resend_headers",
      "-f", "mpegts", url};
  std::vector<char *> ffmpegArgv;
  for (std::string &argument : ffmpegArguments)
    ffmpegArgv.push_back(argument.data());
  ffmpegArgv.push_back(nullptr);

  pid_t ffmpegPid = -1;
  int spawnResult = posix_spawnp(&ffmpegPid, "ffmpeg", nullptr, nullptr,
                                 ffmpegArgv.data(), environ);
  if (spawnResult != 0)
  {
    std::cerr << "Unable to start ffmpeg: " << strerror(spawnResult) << std::endl;
    senderRunning = false;
    trackerThread.join();
    close(endpointLock);
    return 1;
  }

  ffmpegChildPid = ffmpegPid;
  if (senderSignal)
    kill(ffmpegPid, senderSignal);

  int status = 0;
  while (waitpid(ffmpegPid, &status, 0) < 0)
  {
    if (errno == EINTR)
      continue;
    perror("waitpid");
    status = 1 << 8;
    break;
  }
  ffmpegChildPid = -1;
  senderRunning = false;
  trackerThread.join();
  close(endpointLock);

  if (senderSignal)
  {
    std::cout << "Sender stopped" << std::endl;
    return 0;
  }

  if (!WIFEXITED(status) || WEXITSTATUS(status) == 127)
  {
    std::cerr << "FFmpeg stream ended unexpectedly" << std::endl;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
