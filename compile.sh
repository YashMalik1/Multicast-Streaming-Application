#!/bin/bash
rm -rf sender receiver tracker

g++ -std=c++17 sender.cpp -o sender
g++ -std=c++17 receiver.cpp -o receiver $(pkg-config --cflags --libs gtk+-3.0)
g++ -std=c++17 tracker.cpp -o tracker