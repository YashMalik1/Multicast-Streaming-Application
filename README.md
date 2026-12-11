## Internet-Radio-Multicasting-Multimedia-Over-IP
This application uses separate TCP control ports and UDP multicast media:

- Sender registration and heartbeat: TCP `23007`
- Receiver station list and watch/leave control: TCP `23008`
- Media: MPEG-TS over UDP at each sender's configured multicast IP and port

Build:

```bash
./compile.sh
```

Run:

```bash
./tracker
./sender <tracker_ip> 23007 <video_file> "<station_name>" "<description>" <multicast_ip> <multicast_port>
./receiver <tracker_ip> 23008 [receiver_name]
```

Example:

```bash
./sender 127.0.0.1 23007 Up.mp4 "Video One" "First live station" 239.0.0.1 8888
./sender 127.0.0.1 23007 Up.mp4 "Video Two" "Second live station" 239.0.0.2 8889
./receiver 127.0.0.1 23008 "Living Room"
```

Receiver names appear in the terminal output, GTK window titles, and FFplay window title. If omitted, the receiver uses `Receiver-<hostname>-<process_id>`.

Get usage help with `./sender --help` or `./receiver --help`. The tracker accepts `./tracker --help`; while it is running, type `help`, `list`, or `exit`.

FFmpeg and ffplay (with the `libx264` encoder) must be installed and the operating system must route traffic for the selected multicast range on a multicast-capable interface.
Multiple receivers can watch the same station concurrently; the receiver sockets share the multicast port and each joins the group independently. Each multicast IP/port pair must have only one sender process on a machine; the sender now rejects local duplicates and stops its FFmpeg child when it receives Ctrl+C or SIGTERM.
This project will function as follows:

1. The client will initiate a join request to the server to join the multicast group.
2. Subsequently, the server will transmit the station list and site information to the client via TCP.
3. Subsequently, the client will connect to the selected station from the station list.
4. All stations will transmit data regardless of whether the client is connected or not. This functionality is incorporated to simulate real-life scenarios, such as television or radio broadcasting data even when there is no receiver connected.
5. When the receiver connects to a particular station, it will begin receiving live-streaming videos from that station.
6. The receiver can pause, resume, change station, or terminate at any given time from the GUI using a thread.
