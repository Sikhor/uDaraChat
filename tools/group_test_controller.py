#!/usr/bin/env python3
"""Start JWT-authenticated test bots and control group scenarios."""
import argparse
import importlib.util
import os
from pathlib import Path
import random
import shlex
import signal
import subprocess
import sys
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
GREETINGS = (
    "Hey World! Adventure boots on, ready for a party!",
    "Greetings, adventurers! Reporting for duty. Who ordered backup?",
    "Freshly spawned and already looking for trouble.",
    "Hello out there! My inventory is empty, my enthusiasm is full!",
    "Ta-da! Let the group adventures begin!",
    "Last to arrive, first to volunteer for questionable quests.",
)


GROUP_GREETINGS = (
    "Hey, I'm ready to rock!",
    "Reporting for adventure! Let's turn monsters into loot!",
    "Party time! I brought courage, snacks, and questionable tactics!",
    "Backup has arrived! Who needs a hero?",
    "Boots laced, weapons ready, let's rock!",
    "Save some loot for me! I'm ready for trouble!",
)


def load_generator(path):
    spec = importlib.util.spec_from_file_location('dara_token_generator', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.generate_token


class Controller:
    def __init__(self, args, secret, generate):
        self.args, self.secret, self.generate = args, secret, generate
        self.names = [f'{args.prefix}{i:02d}' for i in range(1, 7)]
        self.processes = {}
        self.logs = {}
        self.ready = {}
        self.threads = []
        self.send_lock = threading.Lock()
        self.performance_stop = threading.Event()
        self.performance_thread = None
        self.group_lock = threading.Lock()
        self.groups = {name: None for name in self.names}
        self.greeted_groups = {}
        args.log_dir.mkdir(parents=True, exist_ok=True, mode=0o700)

    def start(self, name):
        if name in self.processes and self.processes[name].poll() is None:
            raise ValueError(f'{name} is already running')
        with self.group_lock:
            self.greeted_groups.pop(name, None)
        token = self.generate(self.secret, name, self.args.days)
        env = dict(os.environ)
        # Never pass the signing secret to child bots.
        env.pop('DARA_ROSTER_TOKEN', None)
        env.pop('DARA_ROSTER_JWT_SECRET', None)
        env.pop('DARA_CHAT_JWT_SECRET', None)
        env.pop('DARA_CHAT_JWT_SECRET_FILE', None)
        env['DARA_CHAT_JWT_TOKEN'] = token
        fd = os.open(self.args.log_dir / f'{name}.log', os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
        log = os.fdopen(fd, 'a', buffering=1)
        ready = threading.Event()
        try:
            proc = subprocess.Popen([str(self.args.bot), '--mode', 'controlled', '--name', name],
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)
        except Exception:
            log.close()
            raise
        self.processes[name], self.logs[name], self.ready[name] = proc, log, ready

        def collect():
            try:
                for line in proc.stdout:
                    line = line.replace(token, '[TOKEN REDACTED]')
                    log.write(line)
                    self.observe_group(name, line.strip())
                    if line.strip() == 'CONTROL READY':
                        ready.set()
                    if 'Received:' in line or 'failed' in line or 'disconnected' in line:
                        print(f'[{name}] {line.rstrip()}', flush=True)
            finally:
                proc.stdout.close()
                log.close()
        reader = threading.Thread(target=collect, daemon=True)
        reader.start()
        self.threads.append(reader)
        deadline = time.monotonic() + self.args.startup_timeout
        while not ready.wait(0.1):
            if proc.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f'{name} did not become ready; inspect {name}.log')
        # The protocol has no positive login acknowledgement. Catch immediate rejection.
        time.sleep(self.args.delay)
        if proc.poll() is not None:
            raise RuntimeError(f'{name} disconnected after login; inspect {name}.log')
        print(f'{name}: connection opened and login sent (not an authentication acknowledgement).')
        greeting = GREETINGS[self.names.index(name)]
        self.send(name, 'world ' + greeting)

    def observe_group(self, name, line):
        prefix = 'Received:GroupInfo:GroupAdmin::'
        if line.startswith(prefix):
            fields = line[len(prefix):].split(';')
            if len(fields) < 5:
                return
            group_id, leader = fields[:2]
            try:
                count, error = int(fields[3]), int(fields[4])
            except ValueError:
                return
            members = [entry.rsplit(',', 1) for entry in fields[5:]]
            if (error != 0 or not group_id or len(members) != count or
                    any(len(entry) != 2 or entry[1] not in ('0', '1') for entry in members)):
                return
            names = {entry[0] for entry in members}
            greet = False
            with self.group_lock:
                for bot in self.names:
                    if bot in names:
                        self.groups[bot] = group_id
                    elif self.groups[bot] == group_id:
                        self.groups[bot] = ''
                        self.greeted_groups.pop(bot, None)
                proc = self.processes.get(name)
                if (name in names and proc is not None and proc.poll() is None and
                        self.greeted_groups.get(name) != group_id):
                    self.greeted_groups[name] = group_id
                    greet = True
            if greet:
                greeting = GROUP_GREETINGS[self.names.index(name)]
                self.send(name, 'group ' + greeting)
        elif line.startswith('CONTROL SENT leave'):
            # A sent command is not a server acknowledgement.
            with self.group_lock:
                self.groups[name] = None
                self.greeted_groups.pop(name, None)
        elif line.startswith('Received:GroupDisbandInfo:'):
            fields = line.split(':', 4)
            if len(fields) == 5 and fields[4] == 'left the group':
                departed = fields[2]
                with self.group_lock:
                    if (departed in self.groups and self.groups[name] and
                            self.groups[departed] == self.groups[name]):
                        self.groups[departed] = ''
                        self.greeted_groups.pop(departed, None)

    def show_groups(self):
        with self.group_lock:
            snapshot = dict(self.groups)
        print('Bot          Process   Last reported group ID')
        for name in self.names:
            proc = self.processes.get(name)
            state = 'running' if proc and proc.poll() is None else 'stopped'
            group = snapshot[name]
            display = 'unknown (no confirmed update)' if group is None else (group or 'none')
            print(f'{name:<12} {state:<9} {display}')
        print('Cached server updates; stopped bots may still belong to their last group.')

    def send(self, name, command, *, paced=True):
        if name not in self.names:
            raise ValueError(f'Unknown bot: {name}')
        proc = self.processes.get(name)
        if proc is None or proc.poll() is not None:
            raise ValueError(f'{name} is stopped; use reconnect {name}')
        with self.send_lock:
            proc.stdin.write(command + '\n')
            proc.stdin.flush()
        print(f'{name} -> {command}', flush=True)
        if paced:
            time.sleep(self.args.delay)

    def stop(self, name):
        proc = self.processes.get(name)
        if proc is None:
            return
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        proc.stdin.close()

    def close(self):
        self.stop_performance()
        for name in list(self.processes):
            self.stop(name)
        for thread in self.threads:
            thread.join(timeout=3)

    def reset(self):
        self.stop_performance()
        for name in self.names:
            proc = self.processes.get(name)
            if proc and proc.poll() is None:
                self.send(name, 'leave')

    def stop_performance(self):
        self.performance_stop.set()
        if self.performance_thread is not None:
            self.performance_thread.join()
            self.performance_thread = None

    def performance_tick(self, index, tick):
        messages = (
            "Dragon tracks by the old watchtower. Bring fire resistance!",
            "Calling all adventurers! The moonlit citadel awaits; healers get first pick of potions!",
            "I spotted glowing runes beneath the crypt. Shields up; the next chest might have teeth!",
            "I found a legendary map! Meet at the tavern after we defeat the goblin king.",
            "Rare spawn in the enchanted forest. Ready your bows and save some loot!",
            "I hear the dungeon guardian waking. Mana full, torches lit, onward to glory!",
        )
        name = self.names[index]
        proc = self.processes.get(name)
        if self.performance_stop.is_set() or proc is None or proc.poll() is not None:
            return
        route = (tick + index) % 3
        text = messages[(tick + index) % len(messages)]
        command = (f'tell {self.args.unreal_character} ' if route == 0 else
                   'world ' if route == 1 else 'zone Dungeon ')
        try:
            self.send(name, command + text, paced=False)
        except (OSError, ValueError) as error:
            print(f'Performance send failed for {name}: {error}', flush=True)

    def start_performance(self, interval=1):
        self.stop_performance()
        self.performance_stop.clear()
        order = list(range(len(self.names)))
        random.shuffle(order)
        slot = interval / len(order)
        # Keep each bot in the middle half of its own slot to leave a gap between sends.
        offsets = [slot * (i + random.uniform(0.25, 0.75)) for i in range(len(order))]

        def run():
            cycle_start = time.monotonic()
            tick = 0
            while not self.performance_stop.is_set():
                for index, offset in zip(order, offsets):
                    if self.performance_stop.wait(max(0, cycle_start + offset - time.monotonic())):
                        return
                    self.performance_tick(index, tick)
                tick += 1
                cycle_start = max(cycle_start + interval, time.monotonic())

        self.performance_thread = threading.Thread(target=run, daemon=True)
        self.performance_thread.start()
        unit = 'second' if interval == 1 else 'seconds'
        print(f'Performance started: each running bot sends every {interval} {unit}, at staggered times. '
              'Use reset or another scenario to stop.')

    def scenario(self, kind, seconds=None):
        if kind not in ('bots', 'unreal', 'unreal-led', 'performance'):
            raise ValueError('scenario must be bots, unreal, unreal-led, or performance')
        if kind == 'performance':
            try:
                interval = 1 if seconds is None else int(seconds)
            except ValueError:
                interval = 0
            if not 1 <= interval <= threading.TIMEOUT_MAX:
                print('Usage: scenario performance [positive whole seconds]')
                return
            self.start_performance(interval)
            return
        self.reset()
        leader = self.names[0]
        if kind == 'unreal-led':
            print(f'In Unreal, leave any old group, then invite {", ".join(self.names[:5])}. '
                  'Bots accept automatically. The sixth bot stays outside.')
            return
        if kind == 'unreal':
            print(f'Ensure {self.args.unreal_character} is connected and outside any old group.')
            input('Press Enter to send the Unreal invitation... ')
            self.send(leader, 'invite ' + self.args.unreal_character)
            input('Accept the invitation in Unreal, then press Enter to invite four bots... ')
            targets = self.names[1:5]
        else:
            targets = self.names[1:]
        for target in targets:
            self.send(leader, 'invite ' + target)
        print('Scenario commands sent. Inspect group roster updates; this is not an assertion of success.')

    def execute(self, line):
        words = shlex.split(line)
        if not words:
            return True
        action, *args = words
        if action in ('quit', 'exit'):
            return False
        if action == 'help':
            print(HELP)
        elif action == 'status':
            for name in self.names:
                p = self.processes.get(name)
                print(f'{name}: {"running" if p and p.poll() is None else "stopped"}')
        elif action == 'groups' and not args:
            self.show_groups()
        elif action == 'scenario' and (len(args) == 1 or (len(args) == 2 and args[0] == 'performance')):
            self.scenario(*args)
        elif action == 'reset' and not args:
            self.reset()
        elif action in ('invite', 'kick') and len(args) == 2:
            self.send(args[0], action + ' ' + args[1])
        elif action == 'leave' and len(args) == 1:
            self.send(args[0], 'leave')
        elif action in ('disconnect', 'reconnect') and len(args) == 1:
            if args[0] not in self.names:
                raise ValueError('Unknown bot')
            self.stop(args[0])
            if action == 'reconnect':
                self.start(args[0])
        else:
            raise ValueError('Unknown command or wrong arguments; type help')
        return True


HELP = '''Commands:
  scenario performance [seconds]  each bot sends at a staggered time (default: 1 second)
  scenario bots        six bots in one group
  scenario unreal      Unreal + five bots; prompts for manual acceptance
  scenario unreal-led  five bots await invitations from Unreal
  invite BOT TARGET    invite another bot or the Unreal character
  kick BOT TARGET      request removal as BOT
  leave BOT            remove BOT from its current group
  disconnect BOT       stop a bot to test offline presence
  reconnect BOT        restart a bot with a fresh JWT
  reset                stop performance; all running bots leave their groups
  groups               show last reported group ID for every bot
  status               show process status (not authenticated/group status)
  quit                 stop all bots and exit
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--unreal-character')
    mode.add_argument('--raid-local', action='store_true', help='run isolated authenticated v2 acceptance tests')
    parser.add_argument('--prefix', default='TestBot')
    parser.add_argument('--days', type=int, default=1)
    parser.add_argument('--delay', type=float, default=1.0)
    parser.add_argument('--startup-timeout', type=float, default=15)
    parser.add_argument('--bot', type=Path, default=ROOT / 'uDaraChatBot')
    parser.add_argument('--token-generator', type=Path, default=ROOT.parent / 'TokenGenerator/token_generator.py')
    parser.add_argument('--secret-file', type=Path,
                        default=Path(os.environ.get('DARA_CHAT_JWT_SECRET_FILE', ROOT.parent / 'secrets/DARA_CHAT_JWT_SECRET')))
    parser.add_argument('--log-dir', type=Path, default=ROOT / 'log' / time.strftime('group-test-%Y%m%d-%H%M%S'))
    args = parser.parse_args()
    if args.raid_local:
        from raid_scenario import run
        run()
        return 0
    if (args.days <= 0 or not 0 <= args.delay < 300 or not 0 < args.startup_timeout < 600 or
            not args.prefix or any(not (c.isalnum() or c == '_') for c in args.prefix) or
            not args.unreal_character or any(c.isspace() or c in ':;\0' for c in args.unreal_character)):
        parser.error('Invalid name, prefix, validity, delay or timeout')
    if args.unreal_character in [f'{args.prefix}{i:02d}' for i in range(1, 7)]:
        parser.error('Unreal character must differ from bot names')
    controller = None
    try:
        secret = os.environ.get('DARA_CHAT_JWT_SECRET')
        if secret is None:
            secret = args.secret_file.read_text(encoding='utf-8').rstrip('\n')
        if not secret or '\n' in secret or '\r' in secret:
            raise ValueError('Signing secret must be one nonempty line')
        generate = load_generator(args.token_generator.resolve())
        args.bot = args.bot.resolve()
        controller = Controller(args, secret, generate)
        for name in controller.names:
            controller.start(name)
        print(f'Logs: {args.log_dir}\n{HELP}')
        while controller.execute(input('group-test> ')):
            pass
    except (EOFError, KeyboardInterrupt):
        print('\nStopping bots.')
    except (OSError, ValueError, RuntimeError) as error:
        print(f'Controller error: {error}', file=sys.stderr)
        return 1
    finally:
        if controller:
            controller.close()
    return 0


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    sys.exit(main())
