#!/usr/bin/env python3
"""Verify immediate x64 client restarts on a running AfterLive QC FFA server.

Requires two available player slots and two consecutive local UDP ports.
Player configstrings, process exits, network ports and timing are checked
on two independently launched clients. Inspect the server journal for the
matching slot and qport transitions. All profiles are unique to the run.
"""
import argparse
import json
import tempfile
import re
import shutil
import subprocess
from probe_protocol91_session import process_kwargs
import time
from pathlib import Path

def prepare_profile(directory, kit):
    for game in ("baseq3", "afterlive"):
        target = directory / game
        target.mkdir(parents=True)
        for file in (kit / game).iterdir():
            if file.name.startswith("fnql_") and file.suffix in (".dll", ".pk3"):
                shutil.copy2(file, target)

def verify_run(evidence, measurements):
    if len(measurements) != 4:
        raise RuntimeError("The control client and all three player sessions must enter play")
    peer, *sessions = measurements
    if len({s["player_configstring"] for s in sessions}) != 1 or (
        peer["player_configstring"] == sessions[0]["player_configstring"]
    ):
        raise RuntimeError("The restarted player did not keep a distinct player slot")

    for m in measurements:
        log = (evidence / f"{m['name']}-{m['attempt']}.log").read_text(encoding="latin1")
        match = re.search(r'"net_qport" is:"(\d+)', log)
        if not match or f"Opening IP socket: 0.0.0.0:{m['udp_port']}\n" not in log:
            raise RuntimeError("Missing qport or unexpected UDP bind")
        m["qport"] = int(match[1])
        if "ERROR:" in log or "\nRC_ACTIVE\n" not in log or "CL_InitCGame:" not in log or (
            "VM_LoadDLL 'fnql_cgamex86_64.dll' ok" not in log
        ):
            raise RuntimeError("Missing active x64 game session")
        if m is peer or m is sessions[-1]:
            if "Client Shutdown (Client quit)" not in log:
                raise RuntimeError("Expected a clean client shutdown")
        if m is peer and log.count("RCx64Join^7 joined the battle.") != len(sessions):
            raise RuntimeError("The independent peer did not observe all three joins")
    if any(a["qport"] == b["qport"] for a, b in zip(sessions, sessions[1:])):
        raise RuntimeError("Random qport repeated. Rerun to exercise the changed-qport path.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", required=True)
    parser.add_argument("--port", type=int, default=28074)
    parser.add_argument("--runtime", required=True, type=Path, help="Windows x64 AfterLive kit with native modules")
    parser.add_argument("--basepath", required=True, type=Path, help="Base path containing the AfterLive assets")
    parser.add_argument("--retail", required=True, type=Path, help="Quake Live Steam install")
    parser.add_argument("--output", required=True, type=Path, help="Parent directory for test profiles and evidence")
    args = parser.parse_args()
    kit = args.runtime.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="reconnect-", dir=args.output.resolve()))
    peer = evidence / "peer"
    main_profile = evidence / "rejoin"
    prepare_profile(peer, kit)
    prepare_profile(main_profile, kit)
    children = []
    measurements = []
    print("Evidence:", evidence, flush=True)

    def start(profile, name, port, frames, previous_exit=None, attempt=0):
        action = "echo RC_ACTIVE; team f"
        if frames:
            action += f"; wait {frames}; quit"
        settings = {
            "fs_basepath": args.basepath.resolve(), "fs_steampath": args.retail.resolve(), "fs_homepath": profile,
            "fs_game": "afterlive", "vm_cgame": 0, "vm_ui": 0, "vm_game": 0,
            "vm_cgameProvider": "fnql", "vm_uiProvider": "fnql", "vm_gameProvider": "fnql",
            "net_enabled": 1, "net_port": port, "name": name, "model": "qc_ranger/default",
            "r_fullscreen": 0, "r_mode": -1, "r_customwidth": 640, "r_customheight": 480,
            "s_initsound": 0, "cl_allowDownload": 0, "com_maxfps": 60, "developer": 1,
            "activeAction": action,
        }
        argv = [str(kit / "fnql.x64.exe"), "+set", "com_headless", "2"]
        for key, value in settings.items():
            argv += ["+set", key, str(value)]
        argv += ["+net_qport", "+connect", args.server]
        log = evidence / f"{name}-{attempt}.log"
        launched = time.monotonic()
        with log.open("wb") as stream:
            child = subprocess.Popen(argv, cwd=kit, stdout=stream, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL, **process_kwargs())
        children.append(child)
        phases = {}
        markers = {
            "socket_open": f"Opening IP socket: 0.0.0.0:{port}\n",
            "challenge_received": ": challengeResponse ",
            "connection_accepted": ": connectResponse ",
            "cgame_initialized": "CL_InitCGame:",
        }
        deadline = launched + 75
        while time.monotonic() < deadline:
            data = log.read_text(encoding="latin1")
            for phase, marker in markers.items():
                if phase not in phases and marker in data:
                    phases[phase] = round(time.monotonic() - launched, 3)
            if "ERROR:" in data or child.poll() is not None:
                raise RuntimeError(f"{name} exited or reported an error. See {log}")
            team = re.search(r'cs (\d+) "n\\' + name + r'\\t\\0\\', data)
            if team and f"{name}^7 joined the battle." in data:
                result = {"name": name, "attempt": attempt, "phases_s": phases, "pid": child.pid, "udp_port": port,
                          "player_configstring": int(team[1]),
                          "launch_to_match_s": round(time.monotonic() - launched, 3)}
                if previous_exit is not None:
                    result.update(relaunch_delay_s=round(launched - previous_exit, 4),
                                  exit_to_match_s=round(time.monotonic() - previous_exit, 3))
                measurements.append(result)
                print(json.dumps(result), flush=True)
                return child
            time.sleep(.025)
        raise TimeoutError(f"{name} did not enter the match. See {log}")

    try:
        witness = start(peer, "RCx64Peer", args.port + 1, 6000)
        stopped = None
        for attempt in range(3):
            last = attempt == 2
            process = start(main_profile, "RCx64Join", args.port, 150 if last else 0, stopped, attempt + 1)
            if witness.poll() is not None:
                raise RuntimeError("Independent peer left during the test")
            if last:
                if process.wait(timeout=45) != 0:
                    raise RuntimeError("Restarted client exited with an error")
            else:
                process.kill()
                process.wait(timeout=10)
                stopped = time.monotonic()
                measurements[-1]["hard_killed"] = True
        if witness.wait(timeout=160) != 0:
            raise RuntimeError("Independent peer exited with an error")
        verify_run(evidence, measurements)
    finally:
        for child in children:
            if child.poll() is None:
                child.kill()
                child.wait()
        (evidence / "measurements.json").write_text(json.dumps(measurements, indent=2))
    print("PASS: two immediate restarts, same UDP port and slot, independent peer stayed in play.", flush=True)

if __name__ == "__main__":
    main()
