"""Isolated checks for offline rendering, reconnection and MIDI score edits."""
import argparse
import json
import os
from pathlib import Path
import tempfile
import time
import wave

from v2_assistant_check import ExternalMcp, apply, error_code, free_port, instance, wait_for
from v2_routing_check import write_wav


def completed(status, expected="completed", timeout=40):
    start = time.monotonic()
    previous = 0
    while True:
        job = status()
        assert previous <= job["progress"] <= 1, job
        previous = job["progress"]
        if job["state"] in ("failed", "cancelled", "completed"):
            assert job["state"] == expected, job
            if expected == "completed":
                assert job["progress"] == 1 and job["format"] == "WAV", job
                for file in job["files"]:
                    with wave.open(file["path"], "rb") as wav:
                        assert wav.getnchannels() == file["channels"]
                        assert wav.getframerate() == job["sampleRate"] == 48000
                        assert wav.getsampwidth() * 8 == job["bitsPerSample"] == 24
                        assert wav.getnframes() == job["frames"] == round(job["durationSeconds"] * 48000)
            return job
        assert time.monotonic() - start < timeout, job
        time.sleep(0.08 if timeout < 60 else 1)


def check_render(command, legacy, peer, port, media):
    command("new_project")
    apply(peer, "session.set_master_gain", {"gainDb": 0, "muted": False})
    source = media / "source.wav"
    write_wav(source, 2, seconds=2)
    command("add_audio_track", file=str(source))
    before = apply(peer, "session.session_status")
    master = media / "master.wav"
    result = command("render_arrangement", path=str(master), to=1.5)
    assert result["state"] == "completed" and result["frames"] == 72000, result
    assert error_code(peer.tool("render.render_arrangement", {"path": str(master)})) == "DestinationExists"
    assert error_code(peer.tool("render.render_arrangement", {"path": str(media.parent / "outside.wav")})) == "FileAccessDenied"
    preview = media / "preview.wav"
    ranges = [{"from": 0.1, "to": 0.3}, {"from": 0.3005, "to": 0.5}, {"from": 1.0, "to": 1.3}]
    assert not legacy("render_arrangement", path=str(preview), ranges=ranges[::-1])["ok"]
    assert not legacy("render_arrangement", path=str(preview), ranges=ranges, to=1)["ok"]
    first = apply(peer, "render.render_arrangement", {"path": str(preview), "ranges": ranges, "analyze": True})
    assert first["state"] == "queued", first
    other = ExternalMcp(port)
    other.connect()
    assert apply(other, "render.render_status", {"path": str(preview)})["jobId"] == first["jobId"]
    result = completed(lambda: apply(other, "render.render_status", {"jobId": first["jobId"]}))
    assert command("render_status", jobId=first["jobId"]) == result
    assert result["ranges"] == ranges and result["stereoCorrelation"] > 0.999
    assert -50 < result["integratedLufs"] < -5 and -20 < result["truePeakDbtp"] < -5, result
    with wave.open(str(master)) as wav, wave.open(str(preview)) as cut:
        audio = wav.readframes(wav.getnframes())
        expected = b"".join(audio[round(r["from"] * 48000) * 6:round(r["to"] * 48000) * 6] for r in ranges)
        assert any(expected) and cut.readframes(cut.getnframes()) == expected
    assert apply(peer, "session.session_status") == before
    apply(peer, "session.set_master_gain", {"gainDb": 12, "muted": False})
    full = apply(peer, "render.render_arrangement", {"path": str(media / "reference.wav"), "to": 1.5})
    completed(lambda: command("render_status", jobId=full["jobId"]))
    with wave.open(str(media / "reference.wav")) as reference:
        audio = reference.readframes(reference.getnframes())
        expected = b"".join(audio[round(r["from"] * 48000) * 6:round(r["to"] * 48000) * 6] for r in ranges)
    apply(peer, "session.set_master_gain", {"gainDb": 0, "muted": True})
    cached = media / "exact.wav"
    job = apply(peer, "render.render_arrangement", {"path": str(cached), "ranges": ranges, "sourceJobId": full["jobId"]})
    completed(lambda: command("render_status", jobId=job["jobId"]))
    with wave.open(str(cached)) as cut:
        assert cut.readframes(cut.getnframes()) == expected
    apply(peer, "session.set_master_gain", {"gainDb": 0, "muted": False})
    (media / "reference.wav").unlink()
    job = apply(peer, "render.render_arrangement", {"path": str(media / "gone.wav"), "ranges": ranges, "sourceJobId": full["jobId"]})
    completed(lambda: command("render_status", jobId=job["jobId"]), "failed")
    assert not legacy("render_status", jobId="unknown")["ok"]
    stems = media / "stems"
    stems.mkdir()
    job = apply(peer, "render.render_arrangement", {"stems": True, "path": str(stems), "to": 0.5})
    assert completed(lambda: command("render_status", jobId=job["jobId"]))["files"]
    target = media / "cancel.wav"
    job = command("render_arrangement", path=str(target), to=3600, **{"async": True})
    assert not legacy("render_arrangement", path=str(target), to=3, **{"async": True})["ok"]
    apply(peer, "render.cancel_render", {"jobId": job["jobId"]})
    completed(lambda: command("render_status", jobId=job["jobId"]), "cancelled")
    assert not target.exists()
    missing = media / "missing" / "failed.wav"
    job = command("render_arrangement", path=str(missing), to=1, **{"async": True})
    assert completed(lambda: command("render_status", jobId=job["jobId"]), "failed")["error"]
    assert not missing.exists() and not list(media.glob(".cydaw-save-*"))
    print("Synchronous WAV, multi-range audio, format, levels, reconnect, stems, cancellation and errors passed", flush=True)


def check_sampler(command, peer, media):
    source = media / "master.wav"
    assert error_code(peer.tool("devices.new_sampler", {
        "files": [str(source), str(media.parent / "outside.wav")]})) == "FileAccessDenied"
    sampler = apply(peer, "devices.new_sampler", {"files": [str(source)]})
    track = "track-id:" + sampler["trackId"]
    status = apply(peer, "devices.sampler_status", {"track": track, "wait": 2})
    assert status["ready"] == 1 and not status["missingFiles"] and not status["failed"]
    params = apply(peer, "devices.list_parameters", {"track": track})["parameters"]
    enable = next(p["key"] for p in params if p["key"].endswith(".sampler.grains"))
    position = next(p["key"] for p in params if p["key"].endswith(".sampler.grainPosition"))
    apply(peer, "devices.set_parameter", {"track": track, "key": enable, "value": 1})
    points = [{"time": 0, "value": 0.125}, {"time": 1, "value": 0.75}]
    assert apply(peer, "automation.add_automation", {"track": track, "key": position, "points": points})["added"] == 2
    path = media / "sampler.cydaw"
    apply(peer, "session.save_project_copy", {"path": str(path)})
    assert not command("open_project", path=str(path)).get("warnings")
    tracks = apply(peer, "tracks.list_tracks")["tracks"]
    track = "track-id:" + next(t["trackId"] for t in tracks if t["name"] == sampler["track"] and t["kind"] == "midi")
    assert command("sampler_status", track=track, wait=2)["ready"] == 1
    restored = command("list_parameters", track=track)["parameters"]
    assert next(p["value"] for p in restored if p["key"] == enable) == 1
    lane = command("list_automation", track=track, key=position)["list"]
    assert [(p["time"], p["value"]) for p in lane] == [(0, 0.125), (1, 0.75)]
    print("Resampling, granular mode, media and position automation survived reopening", flush=True)


def check_score(command, peer, media):
    command("new_project")
    track_id = apply(peer, "tracks.add_midi_track", {"name": "Keys", "instrument": "quartz-instrument"})["trackId"]
    track = "track-id:" + track_id
    note = {"note": 57, "velocity": 0.75, "start": 0.5, "length": 1, "pitch": [[0, -1], [1, 0]],
            "gain": [[0, -12], [0.5, 0, 0.25]], "pan": [[0, -0.5]], "chance": 0.5}
    clip = {"name": "Theme", "startBeats": 0, "lengthBeats": 4, "notes": [note]}
    clips = [clip, dict(clip, startBeats=4), dict(clip, startBeats=8)]
    rejected = peer.tool("clips.add_midi_clips", {"track": track,
                         "clips": [clip, dict(clip, notes=[dict(note, start=3.5)]), clips[2]]})
    assert rejected["isError"] and "clips[1]" in str(rejected), rejected
    assert not apply(peer, "clips.list_notes", {"track": track})["clips"]
    result = apply(peer, "clips.add_midi_clips", {"track": track, "clips": clips})
    assert result["notesAdded"] == 3 and len(set(result["clipIds"])) == 3
    target = {"track": track, "clipId": result["clipIds"][1]}
    assert apply(peer, "clips.add_notes", dict(target, notes=[dict(note, note=60)]))["notesInClip"] == 2
    assert peer.tool("clips.add_notes", dict(target, clipId="missing", notes=[note]))["isError"]
    assert len(apply(peer, "clips.list_notes", target)["clips"]) == 1
    assert apply(peer, "automation.add_automation", {"track": track, "points": [{"time": 0, "valueDb": -3}]})["added"] == 1
    assert peer.tool("automation.add_automation", {"track": track, "clear": True, "points": []})["isError"]
    assert apply(peer, "automation.list_automation", {"track": track})["points"] == 1
    path = media / "score.cydaw"
    before = apply(peer, "session.session_status")
    apply(peer, "session.save_project_copy", {"path": str(path)})
    assert apply(peer, "session.session_status") == before
    assert error_code(peer.tool("session.save_project_copy", {"path": str(path)})) == "DestinationExists"
    command("open_project", path=str(path))
    saved = command("list_notes", track="Keys")["clips"]
    assert [len(c["notes"]) for c in saved if c["name"] == "Theme"] == [1, 2, 1]
    assert saved[-1]["notes"][0]["gain"] == note["gain"]
    cleared = command("clear_notes", track="Keys", clipId=saved[-2]["id"])
    assert cleared["cleared"] == 2, cleared
    assert sum(len(c["notes"]) for c in command("list_notes", track="Keys")["clips"]) == 2
    print("MIDI batch validation, duplicate names, automation, save copy and reopen passed", flush=True)


def check_project(args, command, peer, media):
    import shutil
    project = media / args.project.name
    shutil.copyfile(args.project, project)
    shutil.copytree(args.project.parent / "Audio", media / "Audio")
    opened = command("open_project", path=str(project))
    assert not opened.get("warnings"), opened.get("warnings")
    length = opened["length"]
    print("Opened", len(opened["audioTracks"]), "audio and", len(opened["midiTracks"]), "MIDI tracks,", length, "s", flush=True)
    master = media / "check-master.wav"
    start = time.monotonic()
    request = command("render_arrangement", path=str(master), to=length, analyze=True, **{"async": True})
    print("Accepted after", round(time.monotonic() - start, 2), "s", request, flush=True)
    assert command("render_status", path=str(master))["jobId"] == request["jobId"]
    result = completed(lambda: command("render_status", jobId=request["jobId"]), timeout=900)
    print("Finished after", round(time.monotonic() - start, 2), "s", result, flush=True)
    assert apply(peer, "render.render_status", {"jobId": request["jobId"]}) == result
    assert command("status")["position"] == opened["position"]
    if length >= 102:
        preview = media / "check-preview.wav"
        ranges = [{"from": 0, "to": 12}, {"from": 90, "to": 102}]
        start = time.monotonic()
        job = apply(peer, "render.render_arrangement", {"path": str(preview), "ranges": ranges,
                                                        "sourceJobId": request["jobId"]})
        completed(lambda: command("render_status", jobId=job["jobId"]), timeout=900)
        with wave.open(str(master)) as wav, wave.open(str(preview)) as cut:
            for span in ranges:
                wav.setpos(span["from"] * 48000)
                frames = (span["to"] - span["from"]) * 48000
                assert cut.readframes(frames) == wav.readframes(frames), span
                print("Preview at", span["from"], "s matches master byte for byte", flush=True)
        print("Preview time", round(time.monotonic() - start, 2), "s", flush=True)
        start = time.monotonic()
        sync = command("render_arrangement", path=str(media / "legacy.wav"), to=40, stems=False)
        assert sync["state"] == "completed" and sync["durationSeconds"] == 40
        print("Legacy synchronous export completed after", round(time.monotonic() - start, 2), "s", flush=True)


def check_existing_score(path, command, peer, media):
    # Recreate an arrangement's straight MIDI clips with only public calls.
    command("new_project")
    source = json.loads(path.read_text(encoding="utf-8-sig"))
    clips_added = notes_added = 0
    start = time.monotonic()
    for track in source["midiTracks"]:
        new_id = apply(peer, "tracks.add_midi_track", {"name": track["name"]})["trackId"]
        clips = []
        for clip in track["clips"]:
            assert not clip.get("loop")
            notes = []
            for entry in clip["notes"]:
                note = {key: entry[key] for key in ("note", "velocity", "pitch", "gain", "timbre", "pressure",
                                                     "pan", "chance") if key in entry}
                notes.append(dict(note, start=entry["startBeats"], length=entry["durationBeats"]))
            clips.append(dict(name=clip["name"], startBeats=clip["startBeats"],
                              lengthBeats=clip["lengthBeats"], notes=notes))
        result = apply(peer, "clips.add_midi_clips", {"track": "track-id:" + new_id, "clips": clips})
        assert len(result["clipIds"]) == len(clips)
        clips_added += len(clips)
        notes_added += result["notesAdded"]
    copy = media / "recreated.cydaw"
    apply(peer, "session.save_project_copy", {"path": str(copy)})
    opened = command("open_project", path=str(copy))
    assert not opened.get("warnings"), opened.get("warnings")
    for track in source["midiTracks"]:
        saved = command("list_notes", track=track["name"])["clips"]
        assert sum(len(c["notes"]) for c in saved) == sum(len(c["notes"]) for c in track["clips"])
        for original, restored in zip(track["clips"], saved[-len(track["clips"]):], strict=True):
            for field in ("name", "startBeats", "lengthBeats"):
                assert original[field] == restored[field], (field, original[field], restored[field])
            for a, b in zip(original["notes"], restored["notes"], strict=True):
                assert a["note"] == b["note"] and a["startBeats"] == b["start"] and a["durationBeats"] == b["length"]
                for key in ("velocity", "pitch", "gain", "pan", "pressure", "timbre", "chance"):
                    assert a.get(key) == b.get(key), (key, a.get(key), b.get(key))
    print("MIDI clips, notes and curves verified after reopening:", clips_added, notes_added,
          "in", round(time.monotonic() - start, 2), "s", flush=True)


def run(args, folder):
    media = folder / "Media"
    media.mkdir()
    port = free_port()
    locations = folder / "locations.json"
    folders = {name: str(folder / name) for name in ("cache", "devices", "presets", "mixes", "foundry",
               "pluginExports", "companion", "aiModels", "processings", "downloads", "soundModels", "banks", "controllers")}
    if args.banks:
        folders["banks"] = str(args.banks.resolve())
    locations.write_text(json.dumps({"format": "CyDAW Locations", "version": 1, "folders": folders}), encoding="utf-8")
    env = dict(os.environ, APPDATA=str(folder / "Roaming"), LOCALAPPDATA=str(folder / "Local"),
               HOME=str(folder / "home"), USERPROFILE=str(folder / "home"),
               XDG_CONFIG_HOME=str(folder / "Roaming"), XDG_DATA_HOME=str(folder / "Local"),
               CYDAW_LOCATIONS_FILE=str(locations), CYDAW_DJ_COLLECTION_FILE=str(folder / "dj.json"),
               CYDAW_NO_RECOVERY="1", CYDAW_TEST_VIRTUAL_AUDIO="1", CYDAW_MCP_FILE_ROOT=str(media))
    with instance(args.exe, env, "--hidden", f"--mcp-port={port}", "--mcp-profile=local_controlled",
                  "--mcp-allow-edits") as (process, legacy):
        def command(name_, **fields):
            response = legacy(name_, **fields)
            assert response["ok"], response.get("error")
            return response.get("result", {})

        peer = ExternalMcp(port)
        wait_for(peer.connect, 30, "isolated CyDaw")
        try:
            if args.project:
                check_project(args, command, peer, media)
            elif args.score:
                check_existing_score(args.score, command, peer, media)
            else:
                check_render(command, legacy, peer, port, media)
                check_sampler(command, peer, media)
                check_score(command, peer, media)
        except Exception:
            # Let the isolated studio close its media handles before cleanup.
            legacy("quit")
            process.wait(timeout=12)
            raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--project", type=Path, help="Optional self-contained arrangement for a full render test")
    parser.add_argument("--banks", type=Path)
    parser.add_argument("--score", type=Path, help="Round-trip non-looping MIDI clips from a .cydaw score")
    with tempfile.TemporaryDirectory(prefix="cydaw-production-") as root:
        run(parser.parse_args(), Path(root))
