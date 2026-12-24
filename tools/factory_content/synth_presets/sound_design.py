"""Additional factory patches. SFX names double as a search term in the library.

The transients decay while the key is held. The beds follow note length.
Times in seconds, pitch sweeps in semitones.
"""

# The filter supplies the motion. Leave some key tracking on the resonant
# sounds so the keyboard can also be used to audition different sizes.
AIR = {
    "voice.mode": "Mono", "osc1.level": 0, "osc2.level": 0, "osc3.level": 0, "noise.level": 1,
    "filter.model": "Multimode", "filter.mode": "Band-pass", "filter.key": 0.3, "filter.velocity": 0.12,
    "fenv.sustain": 0, "amp.sustain": 0, "drift": 0,
}

AMBRE = {
    "SFX Airlock Vent": {
        **AIR, "filter.cutoff": 540, "filter.resonance": 0.46, "filter.env": 0.56, "hpf": 180,
        "fenv.attack": 0.018, "fenv.decay": 1.3, "fenv.release": 0.4,
        "amp.attack": 0.009, "amp.decay": 2.4, "amp.release": 0.35,
    },
    "SFX Blade Pass": {
        **AIR, "filter.cutoff": 360, "filter.resonance": 0.63, "filter.env": 0.72, "hpf": 140,
        "fenv.attack": 0.22, "fenv.decay": 0.32, "amp.attack": 0.19, "amp.decay": 0.5, "amp.release": 0.14,
    },
    "SFX Pressure Build": {
        **AIR, "filter.cutoff": 180, "filter.resonance": 0.7, "filter.env": 0.83, "filter.key": 0,
        "fenv.attack": 3.8, "fenv.decay": 0.22, "fenv.release": 0.16,
        "amp.attack": 3.7, "amp.decay": 0.29, "amp.release": 0.12, "hpf": 90,
    },
    "SFX Deep Hull Turbulence": {
        **AIR, "filter.mode": "Low-pass", "filter.cutoff": 340, "filter.env": 0.08, "filter.resonance": 0.65,
        "filter.drive": 0.64,
        "lfo2.shape": "Triangle", "lfo2.rate": 0.34, "lfo2.cutoff": 0.35, "lfo2.amp": 0.21, "hpf": 38,
        "amp.attack": 0.55, "amp.decay": 1.2, "amp.sustain": 0.89, "amp.release": 1.6,
    },
    "Felt Pulse Keys": {
        "osc1.wave": "Triangle", "osc2.wave": "Pulse", "osc2.pw": 0.24, "osc2.level": 0.23,
        "osc2.fine": 3, "noise.level": 0.025, "drift": 0.14, "filter.model": "Cascade", "filter.cutoff": 740,
        "filter.env": 0.33, "filter.key": 0.65, "filter.velocity": 0.54, "fenv.attack": 0.003,
        "fenv.decay": 0.22, "fenv.sustain": 0.08, "amp.attack": 0.009, "amp.decay": 1.4,
        "amp.sustain": 0.18, "amp.release": 0.45, "amp.velocity": 0.72,
    },
}

ALLOY_HIT = {
    "voice.mode": "Mono", "amp.attack": 0.002, "amp.sustain": 0, "fenv.sustain": 0, "f.key": 0.25,
    "f.velocity": 0.15, "fenv.attack": 0.001, "amp.velocity": 0.5,
}

ALLIAGE = {
    "SFX Magnetic Clamp": {
        **ALLOY_HIT, "osc.type": "Sine FM", "osc.ratio": "2.76", "osc.timbre": 0.34, "osc.env": 0.62,
        "osc.octave": -1, "pitch.env": 18, "pitch.decay": 0.048, "noise.level": 0.56, "noise.colour": 0.63,
        "f.type": "Low-pass", "f.cutoff": 550, "f.resonance": 0.44, "f.env": 0.58, "fenv.decay": 0.19,
        "amp.decay": 0.37, "amp.release": 0.14,
    },
    "SFX Reactor Shutdown": {
        **ALLOY_HIT, "osc.type": "Sync", "osc.octave": -1, "osc.timbre": 0.16, "osc.env": 0.47,
        "osc.shape": 0.38, "pitch.env": 23, "pitch.decay": 2.6, "noise.level": 0.1, "sub.level": 0.19,
        "f.cutoff": 460, "f.resonance": 0.43, "f.env": 0.46, "fenv.decay": 2.2, "amp.attack": 0.016,
        "amp.decay": 3.7, "amp.release": 0.55, "lfo1.rate": 13, "lfo1.amp": 0.25,
    },
    "SFX Sonar Return": {
        **ALLOY_HIT, "osc.type": "Sine FM", "osc.ratio": "1.41", "osc.octave": 2, "osc.timbre": 0,
        "osc.env": 0.08, "pitch.env": -2, "pitch.decay": 0.044, "f.type": "Low-pass", "f.cutoff": 3800,
        "f.env": 0.16, "fenv.decay": 0.1, "amp.attack": 0.008, "amp.decay": 1.25, "amp.release": 0.62,
    },
    "SFX Cavitation": {
        **ALLOY_HIT, "osc.type": "Noise Band", "osc.octave": -1, "osc.spread": 0.85, "osc.shape": 0.61,
        "osc.timbre": 0.38, "osc.level": 1, "pitch.env": -20, "pitch.decay": 0.27, "noise.level": 0.27,
        "noise.colour": 0.28, "f.type": "Band-pass", "f.cutoff": 890, "f.resonance": 0.84, "f.env": -0.5, "f.drive": 0.85,
        "fenv.decay": 0.33, "amp.attack": 0.026, "amp.decay": 0.76, "amp.release": 0.24,
    },
    "Rubber Finger Bass": {
        **ALLOY_HIT, "osc.type": "Pulse", "osc.octave": -2, "osc.timbre": 0.34, "osc.env": 0.23,
        "sub.level": 0.2, "pitch.env": 4, "pitch.decay": 0.047, "f.cutoff": 360, "f.env": 0.51,
        "f.resonance": 0.4, "f.drive": 0.32, "f.velocity": 0.45, "fenv.decay": 0.28,
        "amp.decay": 0.62, "amp.sustain": 0.57, "amp.release": 0.12,
    },
}

# Parallel pairs keep the attack independent of the ringing body.
OBJECT = {
    "structure": "1 + 2", "r1.quality": 24, "r2.quality": 16, "balance": 0.42, "velocity.stiffness": 0.55,
    "r1.left": 0.22, "r1.right": 0.29, "r2.left": 0.35, "r2.right": 0.43,
}

BRONZE = {
    "SFX Shipping Container": {
        **OBJECT, "mallet.stiffness": 0.68, "mallet.noise": 0.36, "mallet.colour": 0.45,
        "r1.type": "Plate", "r1.tune": -26, "r1.decay": 2.3, "r1.material": 0.16, "r1.bright": 0.58,
        "r2.type": "Tube", "r2.tune": -17, "r2.decay": 1.12, "r2.material": 0.2,
        "mallet.volume": 0.84, "noise.direct": 0.46, "noise.volume": 0.45, "noise.cutoff": 1250,
        "noise.decay": 0.17, "release": 1.4,
    },
    "SFX Glass Fracture": {
        **OBJECT, "mallet.stiffness": 0.98, "mallet.noise": 0.65, "mallet.colour": 0.93,
        "r1.type": "Beam", "r1.tune": 14, "r1.inharm": 0.36, "r1.hit": 0.84, "r1.decay": 1.55,
        "r1.bright": 0.84, "r1.material": 0.04, "r2.type": "Beam", "r2.tune": 22, "r2.fine": 31,
        "r2.decay": 0.66, "r2.material": 0.14, "r2.bright": 0.89, "r2.hit": 0.88, "r2.inharm": -0.35,
        "mallet.volume": 0.16, "noise.direct": 0.9, "noise.volume": 0.54, "noise.filter": "High-pass",
        "noise.cutoff": 3400, "noise.decay": 0.45, "release": 0.8, "lfo1.shape": "Random", "lfo1.rate": 18,
        "lfo1.tune": 0.13, "lfo1.hit": 0.29,
    },
    "SFX Hydraulic Thud": {
        **OBJECT, "mallet.stiffness": 0.4, "mallet.noise": 0.45, "r1.type": "Membrane", "r1.tune": -25,
        "r1.decay": 1.45, "r1.material": 0.24, "r1.bright": 0.41, "r2.type": "Plate", "r2.tune": -4,
        "r2.decay": 0.58, "r2.material": 0.35, "r2.bright": 0.8, "balance": 0.29, "noise.volume": 0.75,
        "mallet.volume": 0.65, "noise.direct": 0.55,
        "noise.cutoff": 670, "noise.decay": 0.35, "release": 0.82,
    },
    "SFX Ceramic Tick": {
        **OBJECT, "mallet.stiffness": 0.83, "mallet.noise": 0.1, "r1.type": "Marimba", "r1.tune": 7,
        "r1.decay": 0.46, "r1.material": 0.35, "r1.bright": 0.68, "r2.type": "Pipe", "r2.tune": 21,
        "r2.decay": 0.29, "r2.material": 0.27, "balance": 0.28, "release": 0.23,
    },
    "Copper Felt Mallets": {
        **OBJECT, "mallet.stiffness": 0.29, "mallet.noise": 0.12, "mallet.colour": 0.27,
        "r1.type": "Marimba", "r1.decay": 2.8, "r1.material": 0.16, "r1.bright": 0.47, "r1.hit": 0.13,
        "r2.type": "String", "r2.tune": 12, "r2.fine": 4, "r2.decay": 1.35, "r2.material": 0.3,
        "balance": 0.23, "release": 1.1,
    },
}

FM = {
    "voice.mode": "Mono", "a.sustain": 0, "b.sustain": 0, "a.attack": 0.002, "b.attack": 0.001,
    "a.release": 0.19, "b.release": 0.12, "spread": 0.16, "f.type": "Low-pass",
}

SAPHIR = {
    "SFX Pulse Cannon": {
        **FM, "transpose": -18, "a.decay": 0.91, "b.coarse": 3, "b.fine": 470, "b.level": -7,
        "b.decay": 0.21, "c.coarse": 7, "c.level": -16, "c.decay": 0.08, "c.sustain": 0,
        "penv.amount": 42, "penv.decay": 0.38, "f.cutoff": 5200,
    },
    "SFX Terminal Accept": {
        **FM, "a.coarse": 3, "a.decay": 0.34, "b.coarse": 6, "b.level": -24, "b.decay": 0.09,
        "penv.amount": -7, "penv.decay": 0.085, "f.cutoff": 4300, "a.attack": 0.005,
    },
    "SFX Terminal Denied": {
        **FM, "a.wave": "Soft Square", "a.decay": 0.46, "b.coarse": 1, "b.fine": 500, "b.level": -13,
        "b.decay": 0.35, "penv.amount": 7, "penv.decay": 0.32, "f.cutoff": 1900, "a.attack": 0.004,
    },
    "SFX Servo Lift": {
        **FM, "a.wave": "Soft Saw", "a.decay": 1.6, "a.attack": 0.08, "b.fixed": 1, "b.freq": 94,
        "b.level": -10, "b.decay": 1.3, "penv.amount": -19, "penv.decay": 0.88, "f.cutoff": 3200,
        "lfo1.shape": "Triangle", "lfo1.rate": 13, "lfo1.pitch": 0.3, "lfo1.amount": 0.72,
    },
    "Silk Reed Keys": {
        "algorithm": "D→C · B→A", "a.attack": 0.038, "a.decay": 1.6, "a.sustain": 0.6, "a.release": 0.58,
        "b.coarse": 2, "b.level": -20, "b.velocity": 0.83, "b.decay": 0.36, "b.sustain": 0.24,
        "c.level": -15, "c.detune": -5, "c.attack": 0.062, "c.decay": 1.1, "c.sustain": 0.35,
        "d.coarse": 3, "d.level": -22, "d.decay": 0.33, "d.sustain": 0.12, "spread": 0.42, "f.cutoff": 4100,
    },
}

GRAINS = {
    "voice.mode": "Mono", "a.source": "Granular", "b.source": "Granular", "a.pan": -0.24, "b.pan": 0.24,
    "a.level": 0.91, "b.level": 0.66, "filter.key": 0.15, "orb.motion": 0.44, "orb.rate": 0.23,
    "mod6.source": "Mod wheel", "mod6.dest": "Filter · cutoff", "mod6.amount": 0.32,
}

NEBULEUSE = {
    "SFX Ice Field": {
        **GRAINS, "a.texture": "Glass", "a.grain": 0.085, "a.density": 21, "a.spray": 0.74, "a.reverse": 1,
        "b.texture": "Wind", "b.octave": -1, "b.grain": 0.32, "b.density": 10, "b.spray": 0.53,
        "f.cutoff": 3700, "amp.attack": 0.72, "amp.sustain": 0.93, "amp.release": 2.4,
    },
    "SFX Radio Debris": {
        **GRAINS, "a.texture": "Rain", "a.grain": 0.018, "a.density": 43, "a.spray": 0.94, "a.scatter": 0.78,
        "b.texture": "Bells", "b.grain": 0.023, "b.density": 14, "b.spray": 0.73, "b.scatter": 0.57,
        "f.type": "Band-pass", "f.cutoff": 1800, "f.resonance": 0.48, "orb.rate": 1.6,
        "amp.attack": 0.028, "amp.sustain": 1, "amp.release": 0.18,
    },
    "SFX Rift Opening": {
        **GRAINS, "a.texture": "Drone", "a.octave": -2, "a.grain": 0.32, "a.density": 14, "a.reverse": 1,
        "b.texture": "Glass", "b.octave": -1, "b.grain": 0.12, "b.density": 22, "b.reverse": 1,
        "env2.attack": 2.25, "env2.decay": 0.46, "env2.sustain": 0, "env2.release": 0.32,
        "mod7.source": "Env 2", "mod7.dest": "Pitch", "mod7.amount": 0.74,
        "mod8.source": "Env 2", "mod8.dest": "Filter · cutoff", "mod8.amount": 0.62,
        "f.cutoff": 510, "f.resonance": 0.29, "amp.attack": 1.92, "amp.decay": 1.3, "amp.sustain": 0,
        "amp.release": 0.76,
    },
    "SFX Distant Engine": {
        **GRAINS, "a.texture": "Drone", "a.octave": -2, "a.grain": 0.38, "a.density": 18, "a.scatter": 0.04,
        "b.texture": "Wind", "b.octave": -2, "b.grain": 0.21, "b.density": 31, "b.spray": 0.24,
        "f.cutoff": 720, "orb.rate": 0.48, "amp.attack": 0.38, "amp.sustain": 0.94, "amp.release": 1.3,
    },
    "Velvet Constellation Pad": {
        **GRAINS, "voice.mode": "Poly", "voice.count": 10, "a.texture": "Strings", "a.grain": 0.23,
        "a.density": 23, "a.spray": 0.42, "b.texture": "Bells", "b.octave": 1, "b.grain": 0.19,
        "b.density": 9, "b.level": 0.28, "b.spray": 0.18, "orb.rate": 0.07, "f.cutoff": 2850,
        "amp.attack": 0.85, "amp.decay": 1.9, "amp.sustain": 0.82, "amp.release": 1.95,
    },
}

# The two objects share the impacts. The noise envelope only sounds
# on the first hit. Hold the key to hear the entire train of bounces.
BOUNCE = {**OBJECT, "voice.mode": "Mono", "velocity.volume": 0.79, "release": 0.38, "noise.sustain": 0}
BRONZE.update({
    "SFX Coin Drop": {
        "mallet.contact": 0.22,
        **BOUNCE, "mallet.stiffness": 0.94, "mallet.noise": 0.28, "mallet.colour": 0.9,
        "r1.type": "Plate", "r1.tune": 25, "r1.decay": 0.39, "r1.material": 0.03, "r1.bright": 0.75,
        "r2.type": "Beam", "r2.tune": 35, "r2.fine": 28, "r2.decay": 0.19, "r2.bright": 0.86,
        "r2.inharm": 0.22, "bounce.count": 8, "bounce.interval": 198, "bounce.ratio": 0.69, "bounce.retention": 0.78,
    },
    "SFX Rubber Ball": {
        "mallet.contact": 0.31,
        **BOUNCE, "mallet.stiffness": 0.19, "mallet.noise": 0.56, "mallet.colour": 0.39,
        "r1.type": "Membrane", "r1.tune": -13, "r1.decay": 0.22, "r1.bright": 0.24, "r1.material": 0.65,
        "r2.type": "Tube", "r2.tune": 3, "r2.decay": 0.13, "r2.bright": 0.33, "balance": 0.16,
        "bounce.count": 9, "bounce.interval": 370, "bounce.ratio": 0.78, "bounce.retention": 0.83,
    },
    "SFX Ratchet Release": {
        "mallet.contact": 0.88,
        **BOUNCE, "mallet.stiffness": 0.89, "mallet.noise": 0.91, "mallet.colour": 0.86,
        "r1.type": "Beam", "r1.tune": 12, "r1.decay": 0.041, "r1.bright": 0.83, "r1.inharm": 0.46,
        "r2.type": "Plate", "r2.tune": 4, "r2.decay": 0.1, "r2.bright": 0.76,
        "bounce.count": 13, "bounce.interval": 23, "bounce.ratio": 1.17, "bounce.retention": 0.97,
        "lfo1.shape": "Random", "lfo1.rate": 23, "lfo1.tune": 1.7, "lfo1.hit": 0.2,
    },
    "SFX Clockwork Latch": {
        "mallet.contact": 0.68,
        **BOUNCE, "mallet.stiffness": 0.76, "mallet.noise": 0.82, "mallet.colour": 0.83,
        "r1.type": "Plate", "r1.tune": -3, "r1.decay": 0.14, "r1.material": 0.42, "r1.bright": 0.72,
        "r2.type": "Pipe", "r2.tune": 15, "r2.decay": 0.12, "noise.direct": 0.41, "noise.cutoff": 5100,
        "noise.decay": 0.085, "bounce.count": 1, "bounce.interval": 112, "bounce.retention": 0.64,
    },
    "SFX Timber Collapse": {
        "mallet.contact": 0.49,
        **BOUNCE, "mallet.stiffness": 0.42, "mallet.noise": 0.84, "mallet.colour": 0.32,
        "r1.type": "Marimba", "r1.tune": -24, "r1.decay": 0.43, "r1.bright": 0.51, "r1.inharm": 0.35,
        "r2.type": "Beam", "r2.tune": -12, "r2.decay": 0.31, "r2.material": 0.63, "r2.bright": 0.58,
        "noise.direct": 0.54, "noise.cutoff": 1200, "noise.decay": 1.1, "noise.volume": 0.44,
        "bounce.count": 11, "bounce.interval": 220, "bounce.ratio": 0.85, "bounce.retention": 0.87,
        "lfo1.shape": "Random", "lfo1.rate": 11, "lfo1.tune": 8, "lfo1.hit": 0.29,
    },
    "SFX Pinball Spring": {
        "mallet.contact": 0.15,
        **BOUNCE, "mallet.stiffness": 0.72, "mallet.noise": 0.29,
        "r1.type": "String", "r1.tune": -7, "r1.decay": 0.82, "r1.material": 0.2, "r1.bright": 0.73,
        "r2.type": "Plate", "r2.tune": 9, "r2.decay": 0.3, "r2.material": 0.26,
        "bounce.count": 6, "bounce.interval": 103, "bounce.ratio": 0.87, "bounce.retention": 0.75,
        "lfo1.shape": "Sine", "lfo1.rate": 7.6, "lfo1.tune": 3.8, "lfo1.hit": 0.17,
    },
    "SFX Pebbles on Tin": {
        "mallet.contact": 0.62,
        **BOUNCE, "mallet.stiffness": 0.96, "mallet.noise": 0.73, "mallet.colour": 0.94,
        "r1.type": "Plate", "r1.tune": 1, "r1.decay": 0.37, "r1.bright": 0.52, "r1.material": 0.33,
        "r2.type": "Beam", "r2.tune": 15, "r2.decay": 0.16, "r2.bright": 0.78, "r2.inharm": 0.45,
        "bounce.count": 15, "bounce.interval": 54, "bounce.ratio": 1.09, "bounce.retention": 0.9,
        "lfo1.shape": "Random", "lfo1.rate": 21, "lfo1.hit": 0.36, "lfo1.tune": 0.83,
    },
    "SFX Cargo Door Slam": {
        "mallet.contact": 0.38,
        **BOUNCE, "mallet.stiffness": 0.47, "mallet.noise": 0.65, "mallet.colour": 0.38,
        "r1.type": "Plate", "r1.tune": -31, "r1.decay": 2.8, "r1.material": 0.08, "r1.bright": 0.44,
        "r2.type": "Membrane", "r2.tune": -22, "r2.decay": 0.58, "noise.direct": 0.64, "noise.volume": 0.35,
        "noise.cutoff": 570, "noise.decay": 0.45, "bounce.count": 3, "bounce.interval": 91,
        "bounce.ratio": 0.74, "bounce.retention": 0.45, "release": 1.1,
    },
})

AMBRE.update({
    "SFX Steam Brake": {
        **AIR, "filter.cutoff": 850, "filter.resonance": 0.32, "filter.env": 0.39, "hpf": 480,
        "fenv.attack": 0.007, "fenv.decay": 1.1, "amp.attack": 0.012, "amp.decay": 1.8, "amp.release": 0.24,
        "lfo2.rate": 8.3, "lfo2.amp": 0.22,
    },
    "SFX Propeller Flyby": {
        **AIR, "filter.cutoff": 155, "filter.mode": "Low-pass", "filter.env": 0.46, "filter.resonance": 0.55,
        "hpf": 45, "fenv.attack": 1.1, "fenv.decay": 0.85, "amp.attack": 1.18, "amp.decay": 1.56,
        "amp.release": 0.45, "lfo2.shape": "Triangle", "lfo2.rate": 18, "lfo2.amp": 0.86, "lfo2.cutoff": 0.11,
    },
})

ALLIAGE.update({
    "SFX Bubble Pop": {
        **ALLOY_HIT, "osc.type": "Sine FM", "osc.ratio": "1.5", "osc.timbre": 0.025, "osc.env": 0.14,
        "osc.octave": 2, "pitch.env": -22, "pitch.decay": 0.12, "noise.level": 0.04, "f.cutoff": 2200,
        "f.env": 0.1, "fenv.decay": 0.05, "amp.attack": 0.007, "amp.decay": 0.16, "amp.release": 0.11,
    },
    "SFX Plasma Ricochet": {
        **ALLOY_HIT, "osc.type": "Sync", "osc.timbre": 0.21, "osc.env": 0.75, "osc.shape": 0.52,
        "pitch.env": 24, "pitch.decay": 0.31, "noise.level": 0.29, "noise.colour": 0.77,
        "f.cutoff": 1300, "f.env": 0.41, "fenv.decay": 0.36, "amp.decay": 0.72, "amp.release": 0.19,
        "lfo1.rate": 19, "lfo1.amp": 0.69,
    },
})

SAPHIR.update({
    "SFX Glass Scanner": {
        **FM, "a.coarse": 4, "a.decay": 1.25, "a.attack": 0.04, "b.coarse": 7, "b.fine": 331,
        "b.level": -16, "b.decay": 0.46, "penv.amount": -15, "penv.decay": 0.46, "f.cutoff": 6100,
        "lfo1.shape": "Triangle", "lfo1.rate": 6.5, "lfo1.pitch": 0.45, "lfo1.amount": 0.8,
    },
    "SFX Gravity Implosion": {
        **FM, "transpose": -24, "a.wave": "Soft Saw", "a.attack": 0.24, "a.decay": 1.7, "a.release": 0.55,
        "b.coarse": 2, "b.fine": 390, "b.level": -4, "b.decay": 0.48, "penv.amount": 37,
        "penv.decay": 1.08, "f.cutoff": 1650, "spread": 0.36,
    },
})

NEBULEUSE.update({
    "SFX Sand Vortex": {
        **GRAINS, "a.texture": "Rain", "a.octave": -2, "a.grain": 0.043, "a.density": 73,
        "a.spray": 0.98, "a.scatter": 0.76, "b.texture": "Wind", "b.grain": 0.24, "b.density": 21,
        "b.spray": 1, "b.scatter": 0.42, "orb.rate": 0.72, "orb.motion": 0.76, "f.cutoff": 2700,
        "amp.attack": 0.38, "amp.sustain": 1, "amp.release": 1.45,
    },
    "SFX Underwater Ruins": {
        **GRAINS, "a.texture": "Wind", "a.octave": -2, "a.grain": 0.41, "a.density": 24, "a.spray": 0.9,
        "b.texture": "Glass", "b.level": 0.31, "b.octave": -2, "b.reverse": 0.87, "b.grain": 0.31,
        "b.density": 6, "b.scatter": 0.26, "b.spray": 0.93, "f.cutoff": 810, "f.resonance": 0.45,
        "orb.rate": 0.11, "amp.attack": 0.94, "amp.sustain": 0.96, "amp.release": 2.6,
    },
})

BANKS = {"ambre": AMBRE, "alliage": ALLIAGE, "bronze": BRONZE, "saphir": SAPHIR, "nebuleuse": NEBULEUSE}
