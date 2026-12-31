#!/usr/bin/env python3
# A stand-in for Speech Dispatcher: SSIP on a socket. What it is told to say goes to a file, a message a line ("SAY ...", "CANCEL"), and
# "is said" for 25 ms a word.   speech_service.py SOCKET LOG
import os, socketserver, sys, threading, time

path, log = sys.argv[1], open(sys.argv[2], "a", buffering=1)
number = 0
class Client(socketserver.StreamRequestHandler):
    def out(self, *lines):
        with self.lock: self.wfile.write("".join(l + "\r\n" for l in lines).encode())
    def handle(self):
        global number
        self.lock, self.turn = threading.Lock(), 0
        while line := self.rfile.readline().decode().strip():
            if line == "SPEAK":
                self.out("230 OK RECEIVING DATA"); words = []
                while (l := self.rfile.readline().decode().rstrip("\r\n")) != ".": words.append(l[1:] if l.startswith("..") else l)
                number += 1; mine = str(number); self.turn += 1
                self.out("225-" + mine, "225 OK MESSAGE QUEUED"); log.write("SAY " + " ".join(words) + "\n")
                threading.Thread(target=self.end, args=(mine, self.turn, " ".join(words)), daemon=True).start()
            elif line.startswith("CANCEL"): self.turn += 1; log.write("CANCEL\n"); self.out("210 OK CANCELED")
            elif line == "LIST SYNTHESIS_VOICES": self.out("249-Harbour\ten\tnone", "249-Leuchtturm\tde\tnone", "249-Pier\ten-GB\tnone", "249 OK VOICE LIST SENT")
            elif line == "QUIT": self.out("231 HAPPY HACKING"); return
            else: log.write(line + "\n"); self.out("208 OK SET")
    def end(self, mine, turn, words):
        time.sleep(0.05 + 0.025 * len(words.split()))
        if turn == self.turn:
            try: self.out("702-" + mine, "702-1", "702 END")
            except OSError: pass
class Server(socketserver.ThreadingUnixStreamServer): daemon_threads = True
if os.path.exists(path): os.unlink(path)
Server(path, Client).serve_forever()
