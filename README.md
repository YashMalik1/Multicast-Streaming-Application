# Multicast Video Streaming

A small C++17 video-broadcast system: independent senders continuously publish video to multicast groups, a tracker advertises live stations, and receivers choose a station to watch. Media travels directly from sender to receivers; the tracker carries control traffic only.

> **At a glance:** C++17 · TCP/UDP sockets · IPv4 multicast · GTK 3 · FFmpeg / FFplay · MPEG-TS · H.264 / AAC

## What it demonstrates

- Separating a TCP control plane from a UDP multicast media plane.
- Registering stations, sending heartbeats, and expiring disconnected senders.
- Encoding a file as a paced, live MPEG-TS feed with regular H.264 keyframes.
- Joining and leaving multicast groups from independent receiver processes.
- Managing subprocesses, socket lifetimes, GTK's main thread, and concurrent viewers.

## System architecture

![Animated overview of sender encoding, multicast packet flow, receiver decoding, and tracker control traffic](assets/streaming-architecture.gif)

```mermaid
flowchart LR
    subgraph Control["Control plane · TCP"]
        S["Sender process"] -->|"Register + heartbeat · 23007"| T["Tracker"]
        T -->|"Live station snapshots · 23008"| R["Receiver process"]
        R -->|"WATCH / LEAVE · 23008"| T
    end

    subgraph Media["Media plane · UDP multicast"]
        F["FFmpeg<br/>pace + encode H.264/AAC"] -->|"MPEG-TS datagrams"| M(("Multicast<br/>group:port"))
        M --> P["FFplay<br/>demux + decode"]
        P --> W["Video window"]
    end

    S --> F
    R -. "selects advertised group:port" .-> M
    T -. "directory only; no video packets" .- M
```

The tracker never relays video. A sender keeps broadcasting whether or not anyone is watching; each receiver independently joins the advertised multicast endpoint.

## How a stream works

The animation highlights the two independent paths. The sequence diagrams below give the exact message and process order.

### Station discovery and heartbeats

```mermaid
sequenceDiagram
    autonumber
    participant S as Sender process
    participant F as FFmpeg
    participant T as Tracker
    participant R as Receiver process

    S->>T: TCP connect :23007
    S->>T: Register station metadata + multicast endpoint
    S->>F: Start paced file-to-MPEG-TS broadcast
    loop While sender is running
        S->>T: heartbeat (every 2 seconds)
    end
    loop While receiver is connected
        T-->>R: Current live station list (about once per second)
    end
    Note over T: Sender is considered stale after 4 seconds without a heartbeat
```

### Receiver joins and plays a station

```mermaid
sequenceDiagram
    autonumber
    participant U as User
    participant R as Receiver + GTK
    participant T as Tracker
    participant M as Multicast group
    participant P as FFplay

    T-->>R: Station name, description, multicast IP and port
    U->>R: Select station, press Show
    R->>T: WATCH station
    R->>M: Join advertised group and port
    R->>P: Launch FFplay with udp://group:port
    P->>M: Join group and read MPEG-TS datagrams
    P->>P: Demux MPEG-TS; decode H.264 video and AAC audio
    P-->>U: Display decoded video/audio in FFplay window
    U->>R: Close watching window
    R->>P: Stop this receiver's FFplay process
    R->>M: Drop multicast membership
    R->>T: LEAVE station
```

## Sender, tracker, and receiver responsibilities

| Program | Responsibilities |
| --- | --- |
| `sender` | Validates and locks its local multicast IP/port, registers the station over TCP, sends a heartbeat every 2 seconds, and runs FFmpeg for the broadcast lifetime. Ctrl+C or SIGTERM stops its FFmpeg child. |
| FFmpeg (sender) | Reads the source file with `-re`, encodes the first video track as H.264 and the first optional audio track as AAC, and publishes MPEG-TS over UDP multicast. Keyframes are forced every 2 seconds for quicker late joins. |
| `tracker` | Listens for senders on TCP `23007` and receivers on TCP `23008`. It keeps live station metadata, sends station-list snapshots, processes `WATCH`/`LEAVE`, and expires stale senders. |
| `receiver` | Runs GTK on the main thread, displays the tracker’s live stations, sends watch/leave messages, joins the selected group, and manages one playback session per process. An optional receiver name distinguishes its windows. |
| FFplay (receiver) | Opens the advertised `udp://<group>:<port>` endpoint, reads multicast MPEG-TS, demuxes it, decodes H.264/AAC, and displays the actual video in its own window. The GTK watching window is a status/control window, not the video renderer. |

### Ports and transport

| Traffic | Transport | Destination |
| --- | --- | --- |
| Sender registration and heartbeat | TCP | Tracker port `23007` |
| Receiver station list and watch/leave | TCP | Tracker port `23008` |
| Encoded media | UDP multicast | Sender-configured multicast IP and port |

Each multicast IP/port pair should have only one sender on a machine. Receivers can share that endpoint: each receiver and FFplay socket enables address/port reuse and joins the multicast group independently.

## Build and run

### Requirements

- macOS or Linux with a C++17 compiler
- GTK 3 development files and `pkg-config`
- FFmpeg and FFplay; FFmpeg must include the `libx264` encoder
- A network interface and network that permit IPv4 multicast

On macOS with Homebrew:

```bash
brew install gtk+3 ffmpeg
```

Build all three programs:

```bash
./compile.sh
```

Open a terminal for each process. Start the tracker first:

```bash
./tracker
```

Start one or more senders. Give each a unique station name and multicast endpoint:

```bash
./sender 127.0.0.1 23007 Up.mp4 "Video One" "First live station" 239.0.0.1 8888
./sender 127.0.0.1 23007 UpTemp.mp4 "Video Two" "Second live station" 239.0.0.2 8889
```

Start a receiver. The optional name is shown in its terminal and window titles; if omitted, a hostname-and-process-ID name is generated:

```bash
./receiver 127.0.0.1 23008 "Living Room"
./receiver 127.0.0.1 23008
```

Select a station in the receiver menu and press **Show**. The video appears in the separate FFplay window. Close the watching window to leave the station. Stop a sender with **Ctrl+C**.

For machines on a LAN, replace `127.0.0.1` with the tracker’s reachable IP address. Multicast must also be routed and permitted on the participating network; a working TCP connection to the tracker does not imply multicast connectivity.

## Help and tracker commands

```bash
./tracker --help
./sender --help
./receiver --help
```

While the tracker is running, enter:

- `help` — show tracker commands and ports
- `list` — list live stations and viewer counts
- `exit` — stop the tracker

## Project layout

| File | Purpose |
| --- | --- |
| `sender.cpp` | Sender CLI, endpoint lock, tracker connection/heartbeats, FFmpeg launch |
| `tracker.cpp` | TCP listeners, station registry, viewer tracking, stale-station cleanup |
| `receiver.cpp` | Receiver CLI, tracker connection, GTK station picker, watch/leave lifecycle |
| `src/VideoDataFeedManager.cpp` | Multicast socket membership and FFplay process lifecycle |
| `streaminfo.cpp` | Station metadata and control-protocol encoding |
| `compile.sh` | Builds the sender, receiver, and tracker |

## Current scope

- One active station per sender process and one active playback per receiver process.
- Playback runs in FFplay’s separate window; GTK currently provides station selection and status.
- Multicast delivery depends on local firewall, router, Wi-Fi access-point, and interface configuration.
- Control connections and viewer identities are not authenticated or encrypted; this is a learning/demo project, not a hardened public streaming service.

## Potential next steps

- Embed playback into GTK and add pause/resume and explicit stop controls.
- Add reconnection and clearer UI states for tracker or sender loss.
- Add authenticated control messages and richer station/viewer identity.
- Add automated integration tests for multiple senders and receivers on a multicast-capable test network.
