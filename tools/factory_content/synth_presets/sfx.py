"""Synthetic sound effects for eight more instruments. No external samples.

Single hits die away even while held. Textures follow the key. Each effect is
also a playable source for instrument layers, selectors and the studio FX.
"""


def envelope(attack, decay, sustain, release, prefix="amp"):
    return {f"{prefix}.attack": attack, f"{prefix}.decay": decay,
            f"{prefix}.sustain": sustain, f"{prefix}.release": release}


def route(slot, source, destination, amount):
    return {f"mod{slot}.source": source, f"mod{slot}.dest": destination, f"mod{slot}.amount": amount}


MONO = {"voice.mode": "Mono"}

# Colosse. The sequence is a free-running modulation signal, with no tempo sync.
COLOSSE = {
    "SFX Electric Arc": {
        **MONO, "osc1.table": "Digital", "osc1.level": 0.21, "osc1.octave": -2, "osc1.mode": "Fold", "osc1.warp": 0.62,
        "osc2.level": 0, "noise.colour": "White", "noise.level": 1, "pm.ratio": "7", "pm.osc1": 0.53,
        "f1.type": "High-pass", "f1.cutoff": 540, "f2.type": "Low-pass", "f2.cutoff": 6300, "filter.blend": 1,
        "lfo1.shape": "Random", "lfo1.rate": 29, "drive.type": "Hard", "drive.amount": 0.63,
        **envelope(0.001, 0.53, 0, 0.09), **route(1, "LFO 1", "Pitch", 0.73),
        **route(2, "LFO 1", "Volume", 0.85), **route(3, "Velocity", "Drive", 0.22),
    },
    "SFX Turbine Spool": {
        **MONO, "osc1.table": "Harmonic", "osc1.octave": -2, "osc1.position": 0.24,
        "osc2.table": "Metal", "osc2.octave": -1, "osc2.fine": 19, "osc2.level": 0.25,
        "noise.colour": "Breath", "noise.level": 0.42, "f1.cutoff": 390, "f1.resonance": 0.27,
        "unison.voices": 3, "unison.detune": 8, "unison.spread": 0.48,
        **envelope(0.76, 1.8, 0.8, 1.17), **envelope(2.4, 1.1, 0.91, 1.3, "env2"),
        **route(1, "Env 2", "Pitch", 0.87), **route(2, "Env 2", "Filter 1 · cutoff", 0.53),
        **route(3, "Mod wheel", "Phase modulation", 0.54), **route(4, "LFO 1", "Pan", 0.09), "lfo1.rate": 0.59,
    },
    "SFX Packet Loss": {
        **MONO, "osc1.table": "Teeth", "osc1.mode": "Steps", "osc1.warp": 0.71, "osc1.octave": 1,
        "osc2.level": 0, "f1.type": "Band-pass", "f1.cutoff": 1700, "f1.resonance": 0.44,
        "perf.steps": 7, "perf.sync": 0, "perf.rate": 23, "perf.smooth": 0.04, "drive.type": "Crush", "drive.amount": 0.48,
        "perf.step1": 0.91, "perf.step2": -1, "perf.step3": 0.23, "perf.step4": 0.79,
        "perf.step5": -0.91, "perf.step6": -0.98, "perf.step7": -0.2,
        **envelope(0.002, 0.94, 0, 0.075), **route(1, "Sequence", "Pitch", 0.71),
        **route(2, "Sequence", "Volume", 1), **route(3, "Sequence", "Pan", 0.54),
    },
}

# Mosaïque. In a modal source the strike and the ringing body have separate controls.
MOSAIQUE = {
    "SFX Bowed Hull": {
        **MONO, "a.type": "Modal", "a.material": "Metal", "a.exciter": "Bow", "a.octave": -3,
        "a.decay": 3.2, "a.tone": 0.54, "a.pan": -0.19, "b.type": "Modal", "b.material": "String",
        "b.exciter": "Bow", "b.octave": -2, "b.fine": -36, "b.tone": 0.44, "b.pan": 0.19,
        "f1.cutoff": 950, "noise.colour": "Pink", "noise.level": 0.05, "lfo1.rate": 0.23,
        **envelope(0.64, 1.5, 0.82, 1.45), **route(1, "LFO 1", "Pitch", 0.047),
        **route(2, "LFO 1", "A · timbre 1", 0.35), **route(3, "Mod wheel", "Filters · cutoff", 0.4),
    },
    "SFX Ice Splinter": {
        **MONO, "a.type": "Modal", "a.material": "Glass", "a.exciter": "Burst", "a.octave": 2,
        "a.decay": 0.29, "a.level": 0.35, "a.tone": 0.95, "a.strike": 0.74, "a.pan": -0.35,
        "b.type": "Modal", "b.material": "Metal", "b.exciter": "Mallet", "b.semi": 9,
        "b.decay": 0.35, "b.tone": 0.91, "b.strike": 0.58, "b.pan": 0.42, "b.level": 0.16,
        "noise.colour": "Crackle", "noise.level": 0.97, "f1.type": "High-pass", "f1.cutoff": 1400, "f2.cutoff": 9200,
        **envelope(0.001, 0.92, 0, 0.34), **route(1, "Random", "Pitch", 0.16),
        **route(2, "Random", "Pan", 0.22), **route(3, "Velocity", "Noise", 0.33),
    },
    "SFX Folding Portal": {
        **MONO, "a.type": "Harmonic", "a.partials": 25, "a.parity": -0.38, "a.stretch": 0.26,
        "a.octave": -2, "a.bright": -0.34, "b.type": "Wavetable", "b.table": "Voices",
        "b.mode": "Mirror", "b.octave": -1, "b.warp": 0.43, "b.send": 1, "f1.cutoff": 520,
        "f2.type": "Band-pass", "f2.cutoff": 850, "filter.routing": "Parallel", "noise.level": 0.21,
        "fn.sync": 0, "fn.loop": 0, "fn.rate": 0.51, "fn.points": 6, "fn.point1": 0.1, "fn.point2": 0.22,
        "fn.point3": 0.62, "fn.point4": 1, "fn.point5": 0.17, "fn.point6": 0,
        **envelope(0.89, 1.73, 0, 0.7), **route(1, "Function", "Pitch", 0.89),
        **route(2, "Function", "Filters · cutoff", 0.42), **route(3, "Function", "A · timbre 2", 0.64),
        **route(4, "Function", "Pan", 0.39),
    },
}

# Argile. One filter and envelope per side, with deliberately different timings.
ARGILE = {
    "SFX Creature Exhale": {
        **MONO, "osc1.wave": "Rectangle", "osc1.octave": -2, "osc1.pw": 0.28, "osc1.level": 0.43,
        "osc2.level": 0, "noise.level": 0.93, "noise.colour": 0.23, "noise.route": 0.69,
        "filter1.type": "Formant", "filter1.vowel": 0.24, "filter1.cutoff": 620, "filter1.env": 0.29,
        "filter2.type": "BP12", "filter2.cutoff": 420, "filter2.env": 0.28, "filter2.resonance": 0.57,
        **envelope(0.08, 0.94, 0, 0.28, "amp1"), **envelope(0.3, 1.61, 0, 0.38, "amp2"),
        **envelope(0.16, 0.74, 0, 0.23, "fenv1"), **envelope(0.11, 1.46, 0, 0.37, "fenv2"),
        "amp1.pan": -0.15, "amp2.pan": 0.16, "lfo1.rate": 13, "lfo1.pitch": 0.13, "lfo1.cutoff1": 0.18,
    },
    "SFX Shield Breach": {
        **MONO, "osc1.wave": "Noise", "osc2.wave": "Saw", "osc2.octave": -1, "osc2.route": 1,
        "filter1.type": "BP12", "filter1.cutoff": 400, "filter1.resonance": 0.79, "filter1.env": 0.74,
        "filter2.type": "HP12", "filter2.cutoff": 6000, "filter2.env": -0.67, "filter2.drive": 0.54,
        **envelope(0.002, 0.47, 0, 0.12, "amp1"), **envelope(0.047, 0.97, 0, 0.36, "amp2"),
        **envelope(0.003, 0.31, 0, 0.17, "fenv1"), **envelope(0.085, 0.77, 0, 0.28, "fenv2"),
        "lfo1.rate": 27, "lfo1.delay": 0, "lfo1.amp": 0.59, "amp1.pan": -0.34, "amp2.pan": 0.29,
    },
    "SFX Distant Thunder": {
        **MONO, "osc1.wave": "Noise", "osc2.wave": "Noise", "osc2.route": 1, "osc2.level": 1,
        "filter1.type": "LP24", "filter1.cutoff": 130, "filter1.env": 0.58, "filter1.key": 0.24,
        "filter2.type": "LP12", "filter2.cutoff": 98, "filter2.env": 0.21, "filter2.key": 0.24,
        "filter2.resonance": 0.58, "filter2.drive": 0.73, "lfo1.shape": "Random", "lfo1.rate": 6.7,
        "lfo1.cutoff2": 0.18, "lfo1.amp": 0.56, "amp1.pan": -0.29, "amp2.pan": 0.32,
        **envelope(0.011, 0.86, 0, 0.26, "amp1"), **envelope(0.18, 4.2, 0, 1.2, "amp2"),
        **envelope(0.007, 0.19, 0, 0.18, "fenv1"), **envelope(0.25, 2.4, 0, 0.74, "fenv2"),
    },
}

# Opale. Pitch sweeps can act on the played pitch or move only the sync edge.
OPALE = {
    "SFX Photon Needle": {
        **MONO, "osc1.shape": 0.18, "osc1.octave": "4'", "osc1.hardsync": 9,
        "osc2.pitch": 11, "osc2.shape": 0.73, "mix.mode": "AM", "mix.balance": 0.63,
        "pitchenv.amount": 23, "f.cutoff": 5400, "filter.env": 0.35, "noise.level": 0.11,
        **envelope(0.001, 0.23, 0, 0.08), **envelope(0.001, 0.08, 0, 0.08, "fenv"),
    },
    "SFX Drone Dive": {
        **MONO, "osc1.octave": "16'", "osc1.shape": 0.36, "osc1.unison": 3, "osc1.detune": 18,
        "osc2.octave": "32'", "osc2.shape": 0.67, "mix.mode": "Wipe", "mix.balance": 0.31,
        "pitchenv.amount": 21, "f.cutoff": 350, "filter.env": 0.51, "f.resonance": 0.57,
        "lfo1.rate": 17, "lfo1.amp": 0.61, "lfo1.morph": 0.35, "noise.level": 0.31, "noise.colour": -0.29,
        **envelope(0.36, 1.72, 0, 0.51), **envelope(0.25, 1.08, 0, 0.35, "fenv"),
    },
    "SFX Depth Charge": {
        **MONO, "osc1.octave": "32'", "osc1.pitch": -6, "osc1.shape": 0.03, "osc1.retrigger": 1,
        "osc2.level": 0, "mix.balance": 0, "noise.level": 0.42, "noise.colour": -0.82,
        "pitchenv.amount": 22, "f.cutoff": 120, "filter.env": 0.68, "filter.drive": 0.48,
        "filter.key": 0.25, "mix.drive": 0.34, **envelope(0.003, 1.58, 0, 0.62),
        **envelope(0.001, 0.18, 0, 0.18, "fenv"),
    },
}

# Onyx. Fixed oscillators beat against tracked ones. The fixed beacon
# retains its identity when transposing a composite layer.
ONYX = {
    "SFX Warning Beacon": {
        **MONO, "osc1.mode": "Resonance II", "osc1.fixed": 1, "osc1.hz": 704, "osc1.amount": 0.19,
        "osc2.fixed": 1, "osc2.hz": 711, "osc2.level": 0.37, "osc2.mode": "Square", "osc2.amount": 0.11,
        "lfo1.shape": "Square", "lfo1.rate": 2.45, "lfo1.delay": 0, "lfo1.cutoff": 0.84,
        "f.type": "Low-pass", "f.cutoff": 670, "filter.env": 0, "filter.key": 0, **envelope(0.008, 0.17, 0.8, 0.09),
    },
    "SFX Hologram Flicker": {
        **MONO, "osc1.mode": "Resonance III", "osc1.amount": 0.26, "osc1.env.depth": 0.62,
        "osc2.mode": "Double Sine", "osc2.ratio": 5, "osc2.level": 0.15, "pm.21": 0.25,
        "lfo1.shape": "Random", "lfo1.rate": 17.4, "lfo1.delay": 0, "lfo1.distortion": 0.71, "lfo1.cutoff": 0.53,
        "unison.voices": 3, "unison.spread": 0.82, "f.cutoff": 2200, "filter.env": -0.39,
        **envelope(0.086, 0.96, 0, 0.21), **envelope(0.07, 0.25, 0, 0.16, "fenv"),
    },
    "SFX Reactor Hum": {
        **MONO, "octave": -2, "osc1.mode": "Square", "osc1.amount": 0.24, "osc2.mode": "Resonance I",
        "osc2.fixed": 1, "osc2.hz": 62.4, "osc2.amount": 0.46, "pm.21": 0.09, "pm.11": 0,
        "f.cutoff": 370, "filter.drive": 0.27, "filter.env": 0.18, "lfo1.rate": 0.36, "lfo1.distortion": 0.23,
        "lfo1.cutoff": 0.19, **envelope(0.56, 1.1, 0.83, 1.21),
    },
}

# Quartz. Noise and inharmonic ratios enter the phase matrix rather than
# a parallel noise channel. Operator two only modulates the carrier.
QUARTZ = {
    "SFX Wire Snap": {
        **MONO, "ratio.snap": 0, "op1.ratio": 4.26, "op1.decay": 0.42, "op1.sustain": 0,
        "op2.ratio": 9.18, "op2.decay": 0.08, "op2.sustain": 0, "m.21": 0.88, "m.n2": 0.84, "m.n1": 0.07,
        "op3.ratio": 8.65, "op3.level": 0.44, "op3.decay": 0.28, "op3.sustain": 0,
        "noise.tone": 0.78, "f.cutoff": 2600, "filter.env": 0.47,
        **envelope(0.001, 0.079, 0, 0.09, "fenv"), **envelope(0.001, 0.86, 0, 0.23),
    },
    "SFX Faulty Conduit": {
        **MONO, "op1.fixed": 1, "op1.hz": 98, "op2.fixed": 1, "op2.hz": 49.8,
        "m.21": 0.71, "m.22": 0.26, "m.n2": 0.67, "noise.tone": 0.32,
        "lfo1.shape": "Random", "lfo1.rate": 8.3, "lfo1.delay": 0, "lfo1.depth": 0.71,
        "lfo1.amp": 0.76, "lfo1.cutoff": 0.5, "f.cutoff": 1100, "filter.drive": 0.26,
        **envelope(0.033, 0.41, 0.93, 0.17),
    },
    "SFX Sonar Ghost": {
        **MONO, "ratio.snap": 0, "op1.ratio": 3.4, "op1.decay": 1.9, "op1.sustain": 0,
        "op2.ratio": 0.38, "op2.decay": 0.27, "op2.sustain": 0, "m.21": 0.15,
        "op3.ratio": 3.37, "op3.level": 0.46, "op3.attack": 0.46, "op3.decay": 1.63,
        "op3.sustain": 0, "op3.release": 1.3, "op1.release": 1.03, "m.n3": 0.12,
        "f.cutoff": 1800, "f.resonance": 0.34, **envelope(0.009, 2.4, 0.45, 1.33),
    },
}

# Jade. Use contact, damping and key-up noise as part of the gesture.
JADE = {
    "SFX Relay Switch": {
        **MONO, "model": "Reeds", "hammer.hardness": 0.94, "hammer.position": 0.83, "tine.decay": 0.3,
        "tine.damper": 0.016, "tine.bar": 0.1, "tine.harmonics": 0.89, "pickup.tone": 5100,
        "pickup.proximity": 0.87, "noise.thump": 1, "noise.release": 1, "tone.body": -7, "tone.treble": 6,
    },
    "SFX Bent Tine": {
        **MONO, "hammer.hardness": 0.84, "hammer.position": 0.11, "tine.decay": 3.9, "tine.damper": 0.74,
        "tine.bar": 0.98, "tine.harmonics": 1, "pickup.symmetry": 0.06, "pickup.proximity": 0.83,
        "pickup.tone": 8600, "noise.release": 0.09, "drive.amount": 0.38, "tremolo.shape": "Triangle",
        "tremolo.rate": 11.6, "tremolo.depth": 0.83, "tremolo.stereo": 0.56, "chorus.mix": 0.38, "chorus.rate": 3.1,
    },
    "SFX Cable Knock": {
        **MONO, "model": "Struck strings", "hammer.hardness": 0.08, "hammer.position": 0.68,
        "tine.decay": 0.97, "tine.damper": 0.07, "tine.bar": 0.55, "tine.harmonics": 0.38,
        "pickup.tone": 1600, "noise.thump": 0.94, "noise.release": 0.04, "tone.bass": 8, "tone.body": -4,
        "drive.amount": 0.54, "drive.output": -4, "stereo.spread": 0.13,
    },
}

# Dérive. Route the second envelope to the LFO rate to change the speed
# of the flutter independently of its depth.
DERIVE = {
    "SFX Mosquito Pass": {
        **MONO, "unison.mode": "Unison", "unison.thickness": 0.89, "osc1.wave": "Pulse",
        "osc1.shape": 0.79, "osc1.octave": 1, "osc2.wave": "Saw", "osc2.octave": 1,
        "drift": 1, "noise.level": 0.25, "filter.hpf": 620, "filter.env": 0.19, "f.cutoff": 2400,
        "lfo1.shape": "Wander", "lfo1.rate": 11, "lfo1.amount": 0.96, "filter.lfo": 0.33,
        **envelope(0.43, 0.66, 0.87, 0.61), **route(1, "LFO", "Pitch", 0.52),
        **route(2, "LFO", "Osc 2 Detune", 0.77), **route(3, "Mod Wheel", "LFO Rate", 0.38),
    },
    "SFX Gyro Spin Down": {
        **MONO, "osc1.wave": "Triangle", "osc1.octave": -1, "osc2.wave": "Saturated", "osc2.level": 0.21,
        "noise.level": 0.66, "f.cutoff": 560, "f.resonance": 0.45, "filter.env": 0.35,
        "lfo1.shape": "Saw Down", "lfo1.rate": 2.4, "lfo1.amount": 1, "lfo1.retrigger": 1,
        **envelope(0.015, 3.2, 0, 0.51), **envelope(0.004, 2.8, 0, 0.31, "env2"),
        **route(1, "Envelope 2", "Pitch", 0.92), **route(2, "Envelope 2", "LFO Rate", 0.91),
        **route(3, "LFO", "Amp", 0.85),
    },
    "SFX Broken Receiver": {
        **MONO, "osc1.level": 0, "osc2.level": 0, "noise.level": 1, "filter.hpf": 780,
        "f.cutoff": 1600, "f.resonance": 0.59, "filter.env": 0, "filter.lfo": 0.66,
        "lfo1.shape": "Sample & Hold", "lfo1.rate": 13, "lfo1.amount": 1,
        **envelope(0.004, 0.21, 0.67, 0.12), **route(1, "LFO", "Amp", 0.91),
        **route(2, "Velocity", "Resonance", 0.14), **route(3, "Mod Wheel", "LFO Rate", 0.48),
    },
}

SOURCES = {
    "colosse": COLOSSE, "mosaique": MOSAIQUE, "argile": ARGILE, "opale": OPALE,
    "onyx": ONYX, "quartz": QUARTZ, "jade": JADE, "derive": DERIVE,
}
