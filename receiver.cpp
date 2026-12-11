#include <gtk/gtk.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <memory>

#include "streaminfo.cpp"
#include "src/VideoDataFeedManager.cpp"

#define BUFFER_SIZE 4096

std::mutex streamsMutex;
std::vector<std::shared_ptr<StreamInfo>> streams;
std::mutex trackerMutex;
int trackerSocket = -1;
std::string selectedStation;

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

static void sendTrackerControl(const std::string &line)
{
  std::lock_guard<std::mutex> lock(trackerMutex);
  if (trackerSocket >= 0)
  {
    if (!sendAll(trackerSocket, line + "\n"))
      std::cerr << "Could not send viewer update" << std::endl;
  }
}

static void consumeTrackerData(std::string &pending)
{
  size_t newline;
  while ((newline = pending.find('\n')) != std::string::npos)
  {
    std::string line = pending.substr(0, newline);
    pending.erase(0, newline + 1);

    std::vector<std::shared_ptr<StreamInfo>> updated;
    std::istringstream stations(line);
    std::string encoded;
    while (std::getline(stations, encoded, '\t'))
    {
      if (encoded.empty())
        continue;
      try
      {
        StreamInfo parsed(encoded);
        if (!parsed.getName().empty())
          updated.push_back(std::make_shared<StreamInfo>(parsed));
      }
      catch (const std::exception &error)
      {
        std::cerr << "Skipping malformed station entry: " << error.what() << std::endl;
      }
    }

    std::lock_guard<std::mutex> lock(streamsMutex);
    streams = updated;
  }
}

static void handleTracker(const std::string &ipAddress, int port)
{
  while (true)
  {
    int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if (socketFd < 0)
    {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }

    sockaddr_in trackerAddr{};
    trackerAddr.sin_family = AF_INET;
    trackerAddr.sin_port = htons(port);
    if (inet_pton(AF_INET, ipAddress.c_str(), &trackerAddr.sin_addr) <= 0)
    {
      close(socketFd);
      std::cerr << "Invalid tracker IP: " << ipAddress << std::endl;
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }

    if (connect(socketFd, reinterpret_cast<sockaddr *>(&trackerAddr),
                sizeof(trackerAddr)) < 0)
    {
      close(socketFd);
      std::cerr << "Tracker unavailable; retrying on " << ipAddress << ":" << port << std::endl;
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(trackerMutex);
      trackerSocket = socketFd;
    }
    std::cout << "Connected to tracker " << ipAddress << ":" << port << std::endl;

    std::string pending;
    char buffer[BUFFER_SIZE];
    while (true)
    {
      ssize_t received = recv(socketFd, buffer, sizeof(buffer), 0);
      if (received > 0)
      {
        pending.append(buffer, static_cast<size_t>(received));
        consumeTrackerData(pending);
      }
      else
      {
        break;
      }
    }

    {
      std::lock_guard<std::mutex> lock(trackerMutex);
      trackerSocket = -1;
    }
    close(socketFd);
    std::cerr << "Disconnected from tracker; reconnecting" << std::endl;
  }
}

static std::shared_ptr<StreamInfo> findStation(const std::string &name)
{
  std::lock_guard<std::mutex> lock(streamsMutex);
  for (const auto &stream : streams)
  {
    if (stream->getName() == name)
      return stream;
  }
  return nullptr;
}

static void on_player_popup_destroy(GtkWidget *, gpointer)
{
  if (!selectedStation.empty())
  {
    sendTrackerControl("LEAVE\t" + selectedStation);
    selectedStation.clear();
  }
  VideoDataFeedManager::stop();
}

static void on_show_button_clicked(GtkWidget *, gpointer userData)
{
  const char *name = static_cast<const char *>(userData);
  if (!name)
    return;

  std::shared_ptr<StreamInfo> stream = findStation(name);
  if (!stream)
  {
    std::cerr << "Station disappeared before playback started" << std::endl;
    return;
  }

  if (!selectedStation.empty())
    sendTrackerControl("LEAVE\t" + selectedStation);

  VideoDataFeedManager::stop();
  VideoDataFeedManager::start(stream);
  selectedStation = stream->getName();
  sendTrackerControl("WATCH\t" + selectedStation);

  GtkWidget *playerPopup = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(playerPopup),
                       ("Watching " + stream->getName()).c_str());
  gtk_window_set_default_size(GTK_WINDOW(playerPopup), 320, 120);
  GtkWidget *label = gtk_label_new(
      ("Live: " + stream->getName() + "\n" +
       stream->getStreamingIpAddress() + ":" +
       std::to_string(stream->getStreamingPort())).c_str());
  gtk_container_add(GTK_CONTAINER(playerPopup), label);
  g_signal_connect(playerPopup, "destroy",
                   G_CALLBACK(on_player_popup_destroy), nullptr);
  gtk_widget_show_all(playerPopup);
}

static void on_row_selected(GtkListBox *, GtkListBoxRow *row, gpointer)
{
  if (!row)
    return;
  GtkWidget *nameWidget = gtk_bin_get_child(GTK_BIN(row));
  if (!nameWidget)
    return;
  const char *name = gtk_label_get_text(GTK_LABEL(nameWidget));
  if (!name)
    return;
  std::shared_ptr<StreamInfo> stream = findStation(name);
  if (!stream)
    return;

  GtkWidget *popup = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(popup), "Stream Details");
  gtk_window_set_default_size(GTK_WINDOW(popup), 320, 180);

  GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(vbox), 12);
  gtk_container_add(GTK_CONTAINER(popup), vbox);

  gtk_box_pack_start(GTK_BOX(vbox),
                     gtk_label_new(("Name: " + stream->getName()).c_str()),
                     false, false, 0);
  gtk_box_pack_start(GTK_BOX(vbox),
                     gtk_label_new(("Description: " + stream->getDescription()).c_str()),
                     false, false, 0);
  gtk_box_pack_start(GTK_BOX(vbox),
                     gtk_label_new(("Multicast: " + stream->getStreamingIpAddress() + ":" +
                                    std::to_string(stream->getStreamingPort())).c_str()),
                     false, false, 0);

  GtkWidget *show = gtk_button_new_with_label("Show");
  g_object_set_data_full(G_OBJECT(show), "station-name",
                         g_strdup(stream->getName().c_str()), g_free);
  g_signal_connect(show, "clicked", G_CALLBACK(on_show_button_clicked),
                   g_object_get_data(G_OBJECT(show), "station-name"));
  gtk_box_pack_start(GTK_BOX(vbox), show, false, false, 0);
  gtk_widget_show_all(popup);
}

static void populateListbox(GtkWidget *listbox)
{
  GList *children = gtk_container_get_children(GTK_CONTAINER(listbox));
  for (GList *iter = children; iter; iter = iter->next)
    gtk_widget_destroy(GTK_WIDGET(iter->data));
  g_list_free(children);

  std::lock_guard<std::mutex> lock(streamsMutex);
  streams.erase(std::remove_if(streams.begin(), streams.end(),
                               [](const std::shared_ptr<StreamInfo> &stream) {
                                 return !stream->isAlive();
                               }),
                streams.end());

  for (const auto &stream : streams)
  {
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *label = gtk_label_new(stream->getName().c_str());
    gtk_container_add(GTK_CONTAINER(row), label);
    gtk_list_box_insert(GTK_LIST_BOX(listbox), row, -1);
  }
  gtk_widget_show_all(listbox);
}

static gboolean updateListBox(gpointer userData)
{
  populateListbox(GTK_WIDGET(userData));
  return TRUE;
}

static void handleGTK(int *argc, char ***argv)
{
  gtk_init(argc, argv);
  GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(window), "Select Stream");
  gtk_window_set_default_size(GTK_WINDOW(window), 420, 450);

  GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
  gtk_container_add(GTK_CONTAINER(window), vbox);
  GtkWidget *listbox = gtk_list_box_new();
  gtk_box_pack_start(GTK_BOX(vbox), listbox, true, true, 0);
  g_signal_connect(listbox, "row-selected", G_CALLBACK(on_row_selected), nullptr);
  g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
  g_signal_connect(window, "destroy", G_CALLBACK(on_player_popup_destroy), nullptr);

  gtk_widget_show_all(window);
  updateListBox(listbox);
  g_timeout_add_seconds(2, updateListBox, listbox);
  gtk_main();
}

int main(int argc, char *argv[])
{
  if (argc != 3)
  {
    std::cerr << "Usage: " << argv[0] << " <tracker_ip> <23008>" << std::endl;
    return 1;
  }

  std::string trackerIp = argv[1];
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

  std::thread trackerThread(handleTracker, trackerIp, trackerPort);
  trackerThread.detach();
  handleGTK(&argc, &argv);
  VideoDataFeedManager::stop();
  if (!selectedStation.empty())
  {
    sendTrackerControl("LEAVE\t" + selectedStation);
  }
  return 0;
}
