# DragonCam protocol, version 1

The DragonCam phone app connects to a DragonCam source in OBS. OBS listens;
the phone connects. Over USB the plugin runs `adb reverse` so the phone can
reach the same ports on `127.0.0.1`.

## Ports

| Port | Transport | Use |
| --- | --- | --- |
| 47479 | UDP | Discovery in the local network |
| 47479 | TCP | Discovery over USB (`adb reverse`) |
| 47480 and up | TCP | One port per DragonCam source |

## Discovery

The phone sends the ASCII text `DRAGONCAM?1` (UDP broadcast, or over TCP
followed by `\n`). The plugin answers with one JSON object (over TCP followed
by `\n`, then it closes):

```json
{"dragoncam":1,"pc":"STUDIO-PC","sources":[{"name":"Handy 1","port":47480,"busy":false}]}
```

## Stream connection

Every message: `u8 type`, `u32 length` (big-endian), `length` bytes payload.
All numbers are big-endian. Times are microseconds on the phone's monotonic
clock; the plugin maps them to the OBS clock.

### Phone to OBS

| Type | Name | Payload |
| --- | --- | --- |
| 0x01 | HELLO | JSON: `proto`, `device`, `app`, `cameras[]` (`id`, `facing`, `label`, `sizes[]` "WxH", `fps[]`, `zoomMax`, `torch`), `hevc` |
| 0x02 | VIDEO_CONFIG | `u8 codec` (0 H.264, 1 HEVC), `u16 width`, `u16 height`, then codec config (Annex B SPS/PPS/VPS) |
| 0x03 | VIDEO | `i64 pts`, `u8 flags` (bit 0 key frame, bits 1-2 quarter turns clockwise to show the picture upright), Annex B data |
| 0x04 | AUDIO_CONFIG | `u32 sample rate`, `u8 channels` |
| 0x05 | AUDIO | `i64 pts`, interleaved signed 16-bit little-endian PCM |
| 0x06 | STATUS | JSON: `battery`, `charging`, `temp`, `camera`, `zoom`, `torch`, `width`, `height`, `fps` |
| 0x07 | PONG | the 8 bytes of the PING |

### OBS to phone

| Type | Name | Payload |
| --- | --- | --- |
| 0x81 | WELCOME | JSON: `proto`, `pc`, `source`, `plugin` |
| 0x82 | CONFIG | JSON: `camera`, `width`, `height`, `fps`, `bitrate`, `codec` ("h264"/"hevc"), `audio`, `stereo`, `torch`, `zoom`, `focus` ("auto"/"infinity"), `stabilize` |
| 0x83 | PING | `i64` plugin time |
| 0x84 | KEYFRAME | empty: please send a key frame |

The phone sends HELLO first. The plugin answers with CONFIG and sends a new
CONFIG whenever the source settings change. The phone starts or restarts the
encoder as needed and sends VIDEO_CONFIG before the first VIDEO of an encoder.
Either side closes the connection after 6 seconds without data. A new
connection to a source replaces the old one.
