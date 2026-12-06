"""What SDL (the game's own SDL3.dll / libSDL3.so.0) sees: every joystick, whether it is a game controller,
its type, GUID and mapping, and -- with --watch N -- N seconds of live input (buttons pressed,
sticks past a dead zone), so a controller can be checked before playing.

    python tools/pad_probe.py [--watch 10] [--labels]

SDL3's buttons are always by position (a Nintendo-layout pad's bottom button is Cross, as in the
game); --labels also prints what is printed on each face button.
(SDL2 until 2026-12-05: --positional set SDL_GAMECONTROLLER_USE_BUTTON_LABELS=0, which SDL3 does not
read; it is accepted and ignored.)
"""
import ctypes, os, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
build = os.path.join(ROOT, "work", "port", "build")
dll = os.path.join(build, "SDL3.dll") if os.name == "nt" else os.path.join(build, "libSDL3.so.0")
os.environ.setdefault("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")   # as the game: input without window focus
sdl = ctypes.CDLL(dll)
B = ctypes.c_bool
sdl.SDL_GetError.restype = ctypes.c_char_p
sdl.SDL_Init.restype = B
sdl.SDL_Init.argtypes = [ctypes.c_uint32]
sdl.SDL_GetJoysticks.restype = ctypes.POINTER(ctypes.c_uint32)
sdl.SDL_GetJoysticks.argtypes = [ctypes.POINTER(ctypes.c_int)]
sdl.SDL_GetJoystickNameForID.restype = ctypes.c_char_p
sdl.SDL_GetJoystickNameForID.argtypes = [ctypes.c_uint32]
sdl.SDL_IsGamepad.restype = B
sdl.SDL_IsGamepad.argtypes = [ctypes.c_uint32]
sdl.SDL_OpenGamepad.restype = ctypes.c_void_p
sdl.SDL_OpenGamepad.argtypes = [ctypes.c_uint32]
sdl.SDL_GetGamepadType.argtypes = [ctypes.c_void_p]
sdl.SDL_GetGamepadMapping.restype = ctypes.c_void_p
sdl.SDL_GetGamepadMapping.argtypes = [ctypes.c_void_p]
sdl.SDL_GetGamepadButton.restype = B
sdl.SDL_GetGamepadButton.argtypes = [ctypes.c_void_p, ctypes.c_int]
sdl.SDL_GetGamepadButtonLabel.argtypes = [ctypes.c_void_p, ctypes.c_int]
sdl.SDL_GetGamepadAxis.restype = ctypes.c_int16
sdl.SDL_GetGamepadAxis.argtypes = [ctypes.c_void_p, ctypes.c_int]
sdl.SDL_GetVersion.restype = ctypes.c_int
sdl.SDL_free.argtypes = [ctypes.c_void_p]


class GUID(ctypes.Structure):
    _fields_ = [("data", ctypes.c_uint8 * 16)]


sdl.SDL_GetJoystickGUIDForID.restype = GUID
sdl.SDL_GetJoystickGUIDForID.argtypes = [ctypes.c_uint32]
TYPES = ["unknown", "standard", "Xbox 360", "Xbox One", "PS3", "PS4", "PS5", "Switch Pro", "Switch Joy-Con L",
         "Switch Joy-Con R", "Switch Joy-Con pair", "GameCube", "Steam"]
LABELS = ["?", "A", "B", "X", "Y", "Cross", "Circle", "Square", "Triangle"]
BUTTONS = ["South(A/Cross)", "East(B/Circle)", "West(X/Square)", "North(Y/Triangle)", "Back/Select", "Guide/Home",
           "Start", "L3", "R3", "LB/L1", "RB/R1", "Up", "Down", "Left", "Right", "Misc/Capture", "RPaddle1",
           "LPaddle1", "RPaddle2", "LPaddle2", "Touchpad"]
AXES = ["LX", "LY", "RX", "RY", "LT", "RT"]

if not sdl.SDL_Init(0x2000 | 0x200):   # GAMEPAD | JOYSTICK
    sys.exit("SDL_Init failed: %s" % sdl.SDL_GetError())
time.sleep(1.0)                          # let HIDAPI finish talking to the pads
sdl.SDL_PumpEvents()
v = sdl.SDL_GetVersion()
n = ctypes.c_int(0)
ids = sdl.SDL_GetJoysticks(ctypes.byref(n))
print(f"SDL {v // 1000000}.{v // 1000 % 1000}.{v % 1000} ({dll}): {n.value} joystick(s); buttons by position")
opened = []
for i in range(n.value):
    jid = ids[i]
    name = sdl.SDL_GetJoystickNameForID(jid)
    g = sdl.SDL_GetJoystickGUIDForID(jid)
    guid = "".join(f"{b:02x}" for b in g.data)
    gc = sdl.SDL_IsGamepad(jid)
    print(f"  [{i}] {name.decode(errors='replace') if name else '?'}  guid {guid}  game controller: {bool(gc)}")
    if gc:
        c = sdl.SDL_OpenGamepad(jid)
        if not c:
            print("      open failed:", sdl.SDL_GetError())
            continue
        t = sdl.SDL_GetGamepadType(c)
        m = sdl.SDL_GetGamepadMapping(c)
        print(f"      type {TYPES[t] if 0 <= t < len(TYPES) else t}")
        if "--labels" in sys.argv:
            print("      face labels (south east west north): " +
                  " ".join(LABELS[sdl.SDL_GetGamepadButtonLabel(c, b)] if 0 <= sdl.SDL_GetGamepadButtonLabel(c, b) < len(LABELS) else "?"
                           for b in range(4)))
        if m:
            print("      mapping", ctypes.cast(m, ctypes.c_char_p).value.decode(errors="replace")[:220])
            sdl.SDL_free(m)
        opened.append((i, c))
if ids:
    sdl.SDL_free(ids)

if "--watch" in sys.argv and opened:
    secs = float(sys.argv[sys.argv.index("--watch") + 1])
    print(f"watching {secs:.0f} s -- press buttons, move sticks")
    last = {}
    end = time.time() + secs
    while time.time() < end:
        sdl.SDL_UpdateGamepads()
        for i, c in opened:
            pressed = [BUTTONS[b] for b in range(len(BUTTONS)) if sdl.SDL_GetGamepadButton(c, b)]
            axes = [f"{AXES[a]}={sdl.SDL_GetGamepadAxis(c, a)}" for a in range(6)
                    if abs(sdl.SDL_GetGamepadAxis(c, a)) > (8000 if a < 4 else 3000)]
            state = (tuple(pressed), tuple(axes))
            if state != last.get(i):
                last[i] = state
                print(f"  [{i}] {' '.join(pressed) or '-'}  {' '.join(axes)}")
        time.sleep(0.02)
sdl.SDL_Quit()
