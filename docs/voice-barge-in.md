# Voice barge-in on a board without an echo canceller

The round S3 box (Waveshare ESP32-S3-Touch-LCD-1.85C, `KBX_BOARD_WAVESHARE_185C`)
has no speaker loopback, so `audio_aec_active()` is false there. Until this
feature the only way to stop a reply on that board was a tap: the wake word
may not observe while a reply plays (`wakeword.c` `may_observe`) and the spoken
"Stop" (`stop_word.c`) needs the canceller.

`components/kbx_wake/barge_in.c` now barges in by voice on that board without a
canceller. It stops local playback immediately and hands the person's speech to
the open session via fast in-session `{"type":"cancel"}`
(`net_ws_barge_in_cancel`, falling back to `net_ws_talk_start_for_wakeword` if
the socket is not open); nothing on the device refuses or ends a turn.

## How it decides

The reply is the only echo reference the board has. The codec reports the peak
it played (`audio_speaker_level()`, 0..100 = peak/32768 * 100), so that value is
the level of the echo at the microphone minus the speaker-to-microphone loss of
this box in its room (`coupling`). Anything the microphone picks up well above
that expectation is a person. Two stages, because one energy threshold cannot
tell self-echo from a voice when the speaker sits closer to the microphone than
the person does:

| Stage | Trigger | Effect |
| --- | --- | --- |
| duck | `5` frames (`100 ms`, up to `2` consonant/plosive dip frames tolerated) at least `6 dB` over the expected echo | the reply drops `12 dB` for `1300 ms` (`audio_duck`) |
| interrupt | `6` more such frames (`120 ms`, dip-tolerant) over the ducked reply **and** a microphone that did not fall with the duck | playback stops, in-session cancel starts the new turn, the `1.2 s` pre-roll of what the person already said goes with it |

The duck is what makes this safe, and the second half of the trigger is what
makes the duck safe: the reply's own echo falls the whole `12 dB` with the
playback it comes from, so a microphone that fell with it was echo, whatever the
`coupling` constant says. A voice in the room keeps its level and passes. That
keeps a wrong constant (or a different room, speaker or volume) from turning the
box's own answer into a trigger: the first stage may then duck, but the second
never interrupts. A person who speaks and stops is therefore only a short dip,
not a lost answer.

The hand-over keeps the microphone: the reply is cancelled first, and while the
transport tears down (up to `2 s`) the detector keeps reading the observer into
the pre-roll, so the words spoken during that window still travel with the new
turn.

Guardrails in `components/kbx_wake/include/barge_in.h`:

- `KBX_BARGE_SETTLE_US` (`300 ms`): nothing is decided right after a reply
  starts, because the played level lags the first echo.
- `KBX_BARGE_FLOOR_DBFS` (`-55 dBFS` at 1x unboosted observer gain): a quiet
  room is not a voice, also in a pause between sentences.
- `KBX_BARGE_ROOM_MARGIN_DB` (`8 dB`): a voice stands over the room itself. The
  detector already listens between the question and the first word of the reply,
  where no playback explains what the microphone hears; it learns the room's
  level there, so a fan or a server next to the box does not interrupt every
  reply before it starts. `KBX barge?` shows the learned level as `room=`.
- `KBX_BARGE_CLIP_DBFS` (`-1 dBFS`): the box's own speaker at full volume
  overdrives the microphone beside it. Such a frame shows neither a level nor a
  fall with the duck, so it is no sign of a person; a tap still stops the reply.
- `KBX_BARGE_DUCK_LAG_US` (`240 ms`): the dip reaches the microphone only once
  the speaker and I2S buffers have played out. The confirmation counts from
  there; before that every frame is still the reply at full level.
- `KBX_BARGE_REFRACTORY_US` (`2 s`): one barge-in per utterance.
- Nothing acts while the microphone is muted (the observer's mute epoch), and
  nothing acts where `audio_aec_active()` is true: the RLCD 4.2 keeps the wake
  word barge-in and the spoken "Stop" through its canceller. The capability is
  selected on both boards, so with `KBX aec off` on the RLCD this detector is
  the fallback.

`KBX_VOICE_BARGE_IN` (Kconfig, selected by both board profiles) starts the task
from `kombify_main.c`; without PSRAM for the pre-roll the detector still
interrupts, only the spoken pre-roll is dropped.

## Bench calibration (round S3)

`coupling` is a per-board, per-room number. Measure it once per box on the
bench, then keep the default in `barge_in.h` if it matches.

1. Flash a build with `KBX_VOICE_BARGE_IN` (both release profiles select it).
2. `KBX barge?` — expect `ready=1 applies=1`, the defaults (`coupling=24.0 dB`,
   `margin=6.0 dB`, `floor=-55 dBFS`, `preroll=1200 ms`), `room=0 dBFS` (no reply
   yet) and zeroed counters.
3. Start a long agent reply in a quiet room, nobody speaking. Every duck logs
   `voice over the reply: mic .. dBFS, playback .. dBFS, excess .. dB`; a
   correctly calibrated box stays silent here. `KBX barge?` must keep
   `ducks=0 commits=0`.
4. Measure the loss with a reply-and-nothing-else window: play a reply in the
   quiet room and read the pair `mic`/`playback` of the loudest frames (the
   detector logs one line per duck, so provoke one with a knock on the table and
   read that line). The speaker-to-microphone loss is `coupling = playback - mic`
   — the echo is quieter than what played. Set it with
   `KBX barge coupling <dB>` (until reboot) and repeat; the default in
   `barge_in.h` is only a starting point and the setting is what the detector
   uses.
5. Speak over the reply from the listening position (50 cm, normal voice). One
   `voice barge-in: ... excess .. dB` line, playback stops, and the transcript
   of the next turn starts with the words spoken over the reply.

Lower `coupling` if the box dips its reply while nobody speaks (the constant
claims more loss than the room has, so the echo looks like a voice); raise it if
a person has to shout. The confirmation stage protects the answer even when the
constant is wrong, so a mis-set value costs sensitivity, not an interrupted
reply.

## Acceptance on the physical round S3

1. A reply in a quiet room, no person: never interrupted, `commits=0`.
2. A reply in the same room with a TV or music playing: never interrupted by the
   room, `commits=0`.
3. A person speaking over the reply from 50 cm: playback stops within `600 ms`,
   the new turn hears the words spoken over the reply (pre-roll).
4. A cough, a door or one loud word: at most a `1.3 s` dip of the reply, never
   an interrupt.
5. The wake word during a reply still works (it is the detector's sibling, not a
   replacement), and a tap still stops the reply.
6. Muted microphone: no barge-in at all.
7. RLCD 4.2 unchanged with the canceller on: `KBX barge?` shows `applies=0`.

The same evidence belongs in the candidate acceptance run
(`scripts/candidate-acceptance.mjs`) when the physical box is on the bench.
