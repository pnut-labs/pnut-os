#!/usr/bin/env python3
############################################################################
# pnut-os/tools/sim-mesh-test.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""Two simulators talk over MeshCore (RFC 0039).

    tools/sim-mesh-test.py <nuttx-binary>

Starts two copies in a folder of their own, so that they share an air, and
types commands on their consoles: the texts go from Messages through the
mesh program and MeshCore's to Radio, and the same way back, all as whole
programs. tools/lora-air.py makes the air bad, and sends broken packets.
What each step does is said above it; it takes about two minutes, most of
it the packets' own time on the air. The exit status is 0 when each text
arrived, or did not, as it should, and nothing in the logs says otherwise.

The identities are made anew in each run, and no key is printed.
"""

import importlib.util
import os
import random
import re
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))


def tool(name, file):
    spec = importlib.util.spec_from_file_location(
        name, os.path.join(TOOLS, file))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


lora = tool("sim_lora_test", "sim-lora-test.py")
lora_air = tool("lora_air", "lora-air.py")
check = lora.check

MC = "org.pnut.mesh.mc"
PROGRAMS = (MC, "mesh", "data", "radios", "system")     # As they are stopped

BROKEN = 200

# What each calls the other among its contacts

CONTACT = "Quillon"

# MeshCore's kinds of packets, in the first byte's middle bits

DM = 2
RECEIPT = 3
CHANNEL = 5
WAY = 8             # A returned path, with a receipt in it or alone

# An advert's first byte, when it goes across the mesh: a node also tells
# its neighbours of itself, 5 s after its clock is set at the earliest

ADVERT_MESH = 0x11

# A line of the log, wherever it stands on the console

LOG = re.compile(r"\[ *\d+\.\d+\] \[ *([A-Z]+)\] ([^\n]*)\n")

# What the log may warn of: the simulator has no other key for its secrets;
# and a computer with much to do makes any handler late

EXPECTED = re.compile(r"Secrets are sealed under Settings' own key|"
                      r"A [\w' ]+ handler ran \d+ ms")

# What a command of NuttX's could not do.  One line is there at each start:
# the board's init.rc mounts /tmp, which is there already

FAILED = re.compile(r"\b(?:nsh|dd): [^\n]*")
HARMLESS = "nsh: mount: mount failed: 20"

# MeshCore's program says at debug how many packets were nothing for it, once
# a minute at most

PASSED_OVER = re.compile(r"Packets passed over since the last word of it: "
                         r"(\d+)\n")

# A node as `mesh nodes` and `mesh node` print it

NODE = re.compile(r"^([0-9a-f]{64})(?:  (\S+))?\n"
                  r"  ([^,]+), .*?(, a contact)?$", re.M)

# What the mesh command is typed again for: who types it is not known yet, on
# a busy computer; the other simulator sends all the time

AGAIN = re.compile(r"mesh: (the mesh layer is starting|"
                   r"others were sending all the time)")


def eventually(what, true):
    end = time.monotonic() + lora.WAIT
    while not true():
        assert time.monotonic() < end, what
        time.sleep(0.1)


def becomes(get, wanted, what):
    """get() gives what is wanted, now or a little later"""
    end = time.monotonic() + lora.WAIT
    while (got := get()) != wanted and time.monotonic() < end:
        time.sleep(0.1)
    check(got, wanted, what)


class Phone(lora.Copy):
    """A simulator, and what its commands say"""

    def __init__(self, binary, folder):
        super().__init__(binary, folder)
        self.id = self.name = None      # Its node's
        self.running = {}               # Its programs, as services() has them
        self.secrets = [CONTACT]        # What the log may not say, each a
                                        # regular expression

    def ask(self, line):
        """What a command answers: from the line after the prompt's to the
        next prompt, without the log's lines between.  What the console
        echoes is not compared: a tick in the middle of a write makes
        NuttX's simulated serial port repeat a character of it now and then,
        the line's end too"""
        begin = self.console.rfind("\n") + 1
        self.type(line)
        text = LOG.sub("", self.console[begin:])
        return text.partition("\n")[2].lstrip("\n").rpartition("nsh> ")[0]

    def tell(self, line, answer=""):
        """A command whose answer is known"""
        check(self.ask(line), answer, line)

    def ask_mesh(self, words):
        """What a mesh command answers, typed again where it says so"""
        answer = ""

        def answered():
            nonlocal answer
            answer = self.ask(f"mesh {words}")
            return not AGAIN.match(answer)

        eventually(f"mesh {words}: again and again", answered)
        return answer

    def mesh(self):
        """The mesh's state, in the command's words"""
        return re.match(r"[^:]+: (.*)\n", self.ask("mesh"))[1]

    def mesh_is(self, state):
        eventually(f"the mesh is not {state}",
                   lambda: self.mesh().startswith(state))

    def channels(self):
        """The channels joined: {name: id}"""
        return {m[2]: m[1] for m in
                re.finditer(r"^(\S+)  (.*), \w+$", self.ask_mesh("channels"),
                            re.M)}

    def join(self, name):
        answer = self.ask_mesh(f'add "{name}"')
        m = re.fullmatch(rf"(ch:[0-9a-f]+)  {name}, named\n", answer)
        assert m, f"not joined: {answer}"
        self.secrets += [name, m[1]]
        return m[1]

    def nodes(self, words="nodes"):
        """The nodes known: {id: (name, kind, whether a contact)}"""
        return {m[1]: (m[2], m[3], m[4] is not None)
                for m in NODE.finditer(self.ask_mesh(words))}

    def node(self, node):
        """One of them, asked for alone"""
        return self.nodes(f"node {node}")[node]

    def conversations(self):
        """{peer: (id, title and marks, how many messages)}"""
        return {m[2]: (int(m[1]), m[3], int(m[4])) for m in
                re.finditer(rf"^(\d+) +{re.escape(MC)} ([^\s,]+),? ?(.*?)  "
                            r"(\d+) messages, \d+ unread  ",
                            self.ask("messages"), re.M)}

    def messages(self, peer):
        """A conversation's: {id: (way, what became of it, text)}"""
        conversation = self.conversations().get(peer)
        if conversation is None:
            return {}
        return {int(m[1]): (m[2], m[3], m[4]) for m in
                re.finditer(r"^(\d+) +(out|in) +(.*)\n  (.*)$",
                            self.ask(f"messages show {conversation[0]}"),
                            re.M)}

    def texts(self, peer, way):
        """The texts of one way, the oldest first"""
        return [text for _, (w, _, text) in
                sorted(self.messages(peer).items()) if w == way]

    def send(self, peer, text, options=""):
        """A text into Messages: (its state, its number)"""
        self.secrets.append(re.escape(text))
        answer = self.ask(f"messages send {options}{MC} {peer} {text}")
        m = re.match(r"Now (.*): message (\d+) in conversation \d+, ",
                     answer)
        assert m, f"not taken: {answer}"
        return m[1], int(m[2])

    def became(self, peer, number, state):
        eventually(f"message {number} is not {state}", lambda:
                   self.messages(peer)[number][1] == state)

    def services(self):
        """The programs' tasks: {name: (state, pid)}"""
        return {m[1]: (m[2], int(m[3])) for m in
                re.finditer(r"^(\S+) (\w+) (\d+)$", self.ask("svc state"),
                            re.M)}

    def ready(self):
        eventually("a program is not ready", lambda: all(
            self.services().get(name, ("",))[0] == "ready"
            for name in PROGRAMS))

    def runs_on(self):
        """No program died: one that did is started again after 5 s, and all
        goes on as before, but as another task"""
        check(self.services(), self.running, "the programs")

    def starts(self, name):
        """A program that was stopped: from here it runs on"""
        self.tell(f"svc start {name}", "ok\n")
        eventually(f"{name} is not ready",
                   lambda: self.services()[name][0] == "ready")
        self.running[name] = self.services()[name]

    def stop(self, *names):
        for name in names:
            self.tell(f"svc stop {name}", "ok\n")
        eventually(f"not stopped: {names}", lambda: all(
            self.services()[name][0] == "stopped" for name in names))

    def restart(self, name):
        """The whole simulator, its files kept: they are in /tmp, which is
        its memory, so they wait in the computer's folder"""
        os.mkdir(os.path.join(self.folder, name))
        self.stop(*PROGRAMS)
        self.tell(f"cp -r /tmp /data/{name}")
        self.kill()
        self.start()
        self.ready()
        self.stop(*PROGRAMS)
        self.tell("umount /tmp")
        self.tell("mount -t tmpfs /tmp")
        self.tell(f"cp -r /data/{name} /tmp")
        self.tell("svc start system", "ok\n")
        self.ready()
        self.running = self.services()


def packets(path, since=0):
    """The air's packets, but the first ones: [(from, kind, bytes)]"""
    lines = [lora_air.words(line)[1] for line in
             lora.read(path).splitlines() if line.startswith("packet ")]
    data = [(int(w["from"]), bytes.fromhex(w["data"])) for w in lines]
    return [(who, d[0] >> 2 & 0xf, d) for who, d in data[since:]]


def on_air(path, since):
    """Who sent which kind since then"""
    return [packet[:2] for packet in packets(path, since)]


def deliver(sender, receiver, text):
    """A DM that arrives, once, and whose sender hears so"""
    _, number = sender.send(receiver.id, text)
    sender.became(receiver.id, number, "delivered (acknowledged)")
    check(receiver.texts(sender.id, "in").count(text), 1,
          f"{text!r} on the other side")


# 1. Both have a region, an identity made by the shell, and MeshCore on

def begin(phone):
    phone.ready()
    phone.running = phone.services()
    eventually("no Radio", lambda: "Region: none" in phone.ask("radio"))
    phone.tell("settings set radio region EU868")
    eventually("no region", lambda: "Region: EU868" in phone.ask("radio"))
    eventually("MeshCore's program has not come", lambda:
               f"{MC}  MeshCore, MC: quiet, off" in
               phone.ask("messages transports"))

    answer = phone.ask_mesh(f"-m {MC} identity new")
    m = re.match(rf"{re.escape(MC)}: ([0-9a-f]{{64}})\n  (M-[0-9A-F]{{4}}), ",
                 answer)
    assert m, f"no identity: {answer}"
    phone.id, phone.name = m.groups()
    check(phone.name, "M-" + phone.id[:4].upper(), "the node's name")
    phone.secrets += [phone.id[:8], rf"(?i:\b{phone.id[:4]}\b)"]

    phone.tell(f"settings set radio lora.app {MC}")
    phone.mesh_is("on")


# 2. A text into the public channel, which both have without joining it

def public(first, second, air, path):
    channel = first.channels()["Public"]
    check(second.channels(), {"Public": channel}, "the second's channels")
    _, number = first.send(channel, "hello to all", "-g ")
    eventually("no text came", lambda: channel in second.conversations())
    (_, came, text), = second.messages(channel).values()
    check(text, "hello to all", "the second heard")
    assert came.startswith(f"unread, from {first.name}, 0 hops, -96 dBm, "), \
        came
    first.became(channel, number, "sent")
    for phone in first, second:
        check(phone.conversations()[channel][1:],
              ("Public, a group, public", 1), "the conversation")


# 3. A DM to what is no node fails, and is no matter for the log.  One to
# somebody who does not know its sender: three tries, no word

def stranger(first, second, air, path):
    since = len(packets(path))
    _, number = first.send("nobody", "to a peer mistyped")
    first.became("nobody", number, "failed: not-sent")
    _, number = first.send(second.id, "from a stranger")
    first.became(second.id, number, "failed: no-answer")
    check(on_air(path, since), [(1, DM)] * 3, "the air")
    assert first.id not in second.conversations(), "a stranger's text came"


# 4. Each has the other among the contacts: a DM each way.  Of two at once to
# a node that has no way to us yet, the second waits until it is told one

def contacts(first, second, air, path):
    for phone, other in (first, second), (second, first):
        phone.tell(f"contacts add {CONTACT} {MC}:{other.id}",
                   "Added: contact 1\n")
        eventually("the contact's node is not known", lambda:
                   phone.nodes().get(other.id, (0, 0, False))[2])

    since = len(packets(path))
    texts = ["hello, contact", "hello again"]
    for number in [first.send(second.id, text)[1] for text in texts]:
        first.became(second.id, number, "delivered (acknowledged)")
    check(second.texts(first.id, "in"), texts, "the second's")
    check(on_air(path, since),
          [(1, DM), (2, WAY), (1, WAY), (1, DM), (2, RECEIPT)], "the air")
    deliver(second, first, "hello yourself")
    check(first.texts(second.id, "in"), ["hello yourself"], "the first's")


# 5. The receipt of a DM is lost: another try gets another, and the text is
# there once

def lost_receipt(first, second, air, path):
    since = len(packets(path))
    air("rule", "from=2", "to=1", "lose=100")
    _, number = first.send(second.id, "tried again")
    eventually("no receipt was sent", lambda:
               (2, RECEIPT) in on_air(path, since))
    check(second.texts(first.id, "in").count("tried again"), 1,
          "stored before its receipt")
    first.became(second.id, number, "sent")

    air("rule", "from=2", "to=1", "lose=0")
    first.became(second.id, number, "delivered (acknowledged)")
    tries = on_air(path, since).count((1, DM))
    assert tries in (2, 3), f"{tries} tries"
    check(second.texts(first.id, "in").count("tried again"), 1,
          "stored after two tries")


# 6. A channel by its name: a text arrives where it was joined, and none
# does from one that the other has not

def channels(first, second, air, path):
    test = first.join("#pnut-test")
    check(second.join("#pnut-test"), test, "the same name's id")
    check(first.join("#pnut-test"), test, "joined already")
    other = first.join("#pnut-other")
    second.send(test, "in a channel", "-g ")
    eventually("no text came", lambda: test in first.conversations())

    since = len(packets(path))
    first.send(other, "for nobody here", "-g ")
    first.send(test, "back again")
    eventually("no text came", lambda:
               second.texts(test, "in") == ["back again"])
    check(on_air(path, since), [(1, CHANNEL)] * 2, "the air")
    assert other not in second.conversations(), "a channel not joined"
    for phone in first, second:
        check(phone.conversations()[test][1:],
              ("#pnut-test, a group, public", 2), "the conversation")


# 7. LoRa off: a text fails at once. So does the first one into a channel,
# which has its name all the same

def off(first, second, air, path):
    quiet = first.join("#pnut-quiet")
    first.tell("settings set radio lora.app off")
    first.mesh_is("LoRa is off")
    since = len(packets(path))
    check(first.send(second.id, "while off")[0], "failed, off", "a DM")
    check(first.send(quiet, "the first while off", "-g ")[0], "failed, off",
          "a channel's text")
    check(first.conversations()[quiet][1:],
          ("#pnut-quiet, a group, public", 1), "the conversation")
    time.sleep(1)                       # One sent all the same is there then
    check(on_air(path, since), [], "the air")


# 8. MeshCore's program goes: a DM waits for it

def away(first, second, air, path):
    first.tell(f"settings set radio lora.app {MC}")
    first.mesh_is("on")
    first.stop(MC)
    first.mesh_is("starting")
    state, number = first.send(second.id, "while away")
    check(state, "queued", "a DM without the program")
    first.starts(MC)
    first.became(second.id, number, "delivered (acknowledged)")
    check(second.texts(first.id, "in").count("while away"), 1,
          "on the other side")


# 9. The clock set: an advert across the mesh brings the node's name

def advert(first, second, air, path):
    for number, phone, other in (1, first, second), (2, second, first):
        check(other.node(phone.id)[:2], (None, "kind not known"),
              "before the advert")
        assert ": never\n" in phone.ask_mesh("identity"), "an advert went"
        since = len(packets(path))
        answer = phone.ask(f"clock {int(time.time())}")
        assert answer.endswith(", set by the owner\n"), f"clock: {answer}"
        check(phone.ask_mesh("advert"), "Sent, across the mesh\n",
              "an advert")
        becomes(lambda: other.node(phone.id),
                (phone.name, "a person", True), "what the advert brought")
        assert ADVERT_MESH in [data[0] for who, _, data in
                               packets(path, since) if who == number], \
            "no advert that is passed on"
        assert ": never\n" not in phone.ask_mesh("identity"), "not kept"


# 10. Broken packets, random ones and spoiled ones of each kind there was:
# nothing comes of them, and what follows goes as before

def spoiled(chance, good):
    data = bytearray(chance.choice(good[chance.choice(sorted(good))]))
    for _ in range(chance.randint(1, 8)):
        data[chance.randrange(len(data))] ^= 1 << chance.randrange(8)
    end = chance.randrange(4)
    if end == 0:
        del data[chance.randint(1, len(data)):]
    elif end == 1:
        data += chance.randbytes(chance.randint(1, 8))
    return bytes(data)


def noise(path, data):
    packet = lora_air.packet(*lora.CHANNEL.split(), "hex:" + data.hex(), [])
    lora_air.send(path, packet)
    time.sleep(lora_air.airtime_ms(packet) / 1000)


def broken(first, second, air, path):
    phones = first, second
    before = [phone.conversations() for phone in phones]
    second.tell(f"settings set {MC} log.level debug")
    said = len(second.console)

    def passed_over():
        second.tell("true")
        return [int(n) for n in PASSED_OVER.findall(second.console[said:])]

    chance = random.Random(1)
    good = {}
    for _, kind, data in packets(path):
        good.setdefault(kind, []).append(data)

    # A word of them counts all that came before it: more than were asked
    # for, until one has told of a good part

    sent = told_of = words = 0
    while sent < BROKEN or told_of < BROKEN // 4:
        assert sent < 2 * BROKEN, "no word of the packets passed over"
        so_far = sent
        for sent in range(sent + 1, sent + 11):
            noise(path, spoiled(chance, good) if sent % 2 else
                  chance.randbytes(255 if sent % 50 == 0 else
                                   chance.randint(1, 24)))
        if len(passed_over()) > words:
            words = len(passed_over())
            told_of = so_far

    # A few are lost, since each simulator tells of its node by itself now

    heard = sum(passed_over())
    assert heard >= told_of * 9 // 10, f"heard {heard} of {told_of}"

    deliver(first, second, "after the broken ones")
    deliver(second, first, "here too")
    for phone, had in zip(phones, before):
        had = {peer: c[2] for peer, c in had.items()}
        had[(second if phone is first else first).id] += 2
        check({peer: c[2] for peer, c in phone.conversations().items()}, had,
              "the messages")
    second.tell(f"settings set {MC} log.level info")


# 11. Each simulator starts again, its files kept: all is there

def restart(first, second, air, path):
    for name, phone, other in (("files1", first, second),
                               ("files2", second, first)):
        def known():
            return (phone.ask_mesh("identity"), phone.channels(),
                    phone.nodes(), phone.conversations())

        before = known()
        phone.restart(name)
        phone.mesh_is("on")
        becomes(known, before, "after a restart")
        deliver(phone, other, f"from {name}")
        deliver(other, phone, f"to {name}")


STEPS = (public, stranger, contacts, lost_receipt, channels, off, away,
         advert, broken, restart)


def logs(phone):
    """The log warns of nothing, and tells of nobody above debug; and no
    command of NuttX's failed"""
    secret = re.compile("|".join(phone.secrets))
    for level, text in LOG.findall(phone.console):
        assert level in ("DEBUG", "INFO") or EXPECTED.search(text), \
            f"the log: {level} {text}"
        assert level == "DEBUG" or not secret.search(text), \
            f"the log tells too much: {text}"
    for text in FAILED.findall(phone.console):
        check(text, HARMLESS, "a command of NuttX's")


def talk(first, second, air, path):
    """The test: air(...) runs the tool, path is the air's file"""
    begun = time.monotonic()

    def passed(number, step):
        for phone in first, second:
            phone.runs_on()
        print(f"{number:2} {step.__name__}: {time.monotonic() - begun:.1f} s",
              flush=True)

    for phone in first, second:
        begin(phone)
    assert first.id != second.id, "the same node twice"
    passed(1, begin)
    for number, step in enumerate(STEPS, 2):
        step(first, second, air, path)
        passed(number, step)

    for phone, other in (first, second), (second, first):
        phone.secrets += other.secrets
        logs(phone)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if lora.run(sys.argv[1], talk, Phone) != 0:
        return 1

    print("passed: two simulators talk over MeshCore")
    return 0


if __name__ == "__main__":
    sys.exit(main())
