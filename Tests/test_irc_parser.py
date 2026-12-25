#!/usr/bin/env python3
"""Compile the real IRC parser from the Objective-C++ adapter without iOS."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "Sources/Chat/Emote/RNLive/tpK-chat-emotes.mm").read_text()
start = source.index("namespace TPKChatIRC {")
end_marker = "} // namespace TPKChatIRC"
end = source.index(end_marker, start) + len(end_marker)
parser = source[start:end]
harness = r'''
#include <cassert>
#include <iostream>
int main() {
    using namespace TPKChatIRC;
    std::vector<std::pair<std::string, std::string>> rooms;
    auto observe = [&](const std::string &channel, const std::string &room) {
        rooms.emplace_back(channel, room);
    };
    auto resolve = [](const std::string &channel, const std::string &room, const std::string &word) {
        return channel == "offline" && room == "1234" && word == "Wave"
            ? std::string("tpk_test") : std::string();
    };
    const std::string state = "@room-id=1234;slow=0 :tmi.twitch.tv ROOMSTATE #offline\r\n";
    assert(Frame(state, resolve, observe) == state);
    assert(rooms.size() == 1 && rooms[0].first == "offline" && rooms[0].second == "1234");

    const std::string message = "@room-id=1234;emotes= :a!a@a.tmi.twitch.tv PRIVMSG #offline :Wave\r\n";
    assert(Frame(message, resolve, observe).find("emotes=tpk_test:0-3") != std::string::npos);

    const std::string other = "@room-id=9876;emotes= :a!a@a.tmi.twitch.tv PRIVMSG #other :Wave\r\n";
    assert(Frame(other, resolve, observe) == other);

    const std::string unicode = "@room-id=1234;emotes= :a!a@a.tmi.twitch.tv PRIVMSG #offline :😀 Wave\r\n";
    assert(Frame(unicode, resolve, observe).find("tpk_test:2-5") != std::string::npos);

    const std::string native = "@room-id=1234;emotes=25:0-3 :a!a@a.tmi.twitch.tv PRIVMSG #offline :Wave\r\n";
    assert(Frame(native, resolve, observe) == native);

    const std::string malformed = "@room-id=1234 :tmi.twitch.tv ROOMSTATE #\r\n";
    auto size = rooms.size();
    assert(Frame(malformed, resolve, observe) == malformed && rooms.size() == size);
    assert(Frame(state + message, resolve, observe).find("emotes=tpk_test:0-3") != std::string::npos);
    std::cout << "7 IRC parser regression cases passed\n";
}
'''
includes = "#include <string>\n#include <vector>\n#include <functional>\n#include <charconv>\n#include <cstdint>\n"
with tempfile.TemporaryDirectory() as temp:
    cpp = Path(temp) / "irc.cpp"
    binary = Path(temp) / "irc-tests"
    cpp.write_text(includes + parser + "\n" + harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
