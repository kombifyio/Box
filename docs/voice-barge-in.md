# Voice barge-in on the S3 boards

A person interrupts a reply by speaking, on the round box (Waveshare
ESP32-S3-Touch-LCD-1.85C) and on the RLCD 4.2. While a reply plays, no microphone
sound goes to the server: what is left of a loud reply in it would be heard there as a
question, and the box would answer itself. `components/kbx_wake/barge_in.c` listens on
the box instead. It stops local playback at once and hands
the person's speech to the open session via in-session `{"type":"cancel"}`
(`net_ws_barge_in_cancel`, falling back to `net_ws_talk_start_for_wakeword` if the
socket is not open). Nothing on the device refuses or ends a turn.

The RLCD 4.2 also has a speaker loopback and an echo canceller (`aec_stage.c`). There
the wake word (`wakeword.c`) and the spoken "Stop" (`stop_word.c`) keep listening
through the reply. The round box has neither while a reply plays.

**On a loud RLCD 4.2 only "Stop", the wake word or a tap interrupts.** A free voice does so
only once the filter has proven, on the reply that plays, that it takes the reply out: what
it leaves must stand no more than `8 dB` over what was played
(`KBX_BARGE_LEAK_PROVEN_DB`). Before that, in the first seconds after a restart, and
whenever the speaker distorts too much for the filter, the detector only learns and never
touches the reply. `KBX barge?` says which of the two holds (`voice=yes` or `voice=no`).
The round box has no other way to be stopped by voice, so its detector always acts.

On both boards a proven filter decides without a quieter reply ("How it decides"). In
recordings of two answers on the RLCD 4.2 at volume 100 without a voice the reply fell
silent 5 times in 56 s, never with an interruption; a recorded "Stop" and "Hey Kubi" ended
the reply 0.15 s after they began. One loud word is enough there, so a loud cough can end a
reply too. The round box asks for more.

The speaker sits a few centimetres from the microphones. In them the reply is up
to 25 dB louder than its own samples and louder than a person in front of the box,
so no level threshold can tell the two apart. The box therefore takes the reply out
of the microphone first and judges only what is left.

## Taking the reply out

- **What was played** (`audio.c`, `speaker_played_isr`). Each I2S buffer is copied
  as it leaves for the speaker, after volume and duck. Speaker and microphone run on
  one clock, so the distance between a microphone frame and the frame played at that
  moment is constant for the whole run. It is read off the two I2S interrupts;
  `KBX barge?` shows `known=1` once it holds. `audio_observer_read_echo_16k()`
  returns both sides of the same 20 ms.
- **A microphone that stays linear** (`mic_near_speaker`). While a reply plays, the
  microphone preamplifier runs at 12 dB instead of 37.5 dB (RLCD 4.2: 30 dB). At the
  normal setting the speaker overdrives it, and what is cut off there no filter brings
  back. Every other reader (uplink, USB microphone, wake word) gets the samples back at
  their normal level.
- **With the echo canceller** (`broker_aec_block`). The canceller gets the microphone at
  the low setting and the loopback lowered by as much, so the path it has learned stays
  the same; its result is lifted afterwards. The detector does not use that result and
  does not wait for it: it needs the microphone within 300 ms, while the playback copy is
  still there, and reads it directly, as on the round box. Canceller and detector run on
  core 0; the wake word and "Stop" fill core 1.
- **The filter** (`echo_filter.h`). A normalised LMS filter with 96 taps at 16 kHz
  (6 ms) learns the path from the reply itself, in the first seconds after a restart,
  and keeps it from one reply to the next. On recordings of the round box at full
  volume it removes 24 dB in the median. While a voice is heard it does not learn.

## How it decides

What the filter leaves still rises and falls with the reply. `barge_in.h` learns how
far that rest stands over what was played (`leak`) and adds up, frame by frame, how
far the rest stands above it. A loud syllable of the reply hides a voice for a moment
and costs little; a pause shows it and counts much.

**Once the filter has proven itself** (`leak` up to `8 dB`, after the first seconds of the
first reply) the reply is never made quieter, only silent for a moment. At volume 100 loud
vowels and hard changes of sound still stand out every few seconds, and a dip took up to
`1.3 s` each time. In the silence nothing of the reply is left, so a voice that is still
there interrupts it; without one the reply goes on after about `0.2 s`. The two boards ask
for different things (`kbx_barge_rule_t`):

| | Round box | RLCD 4.2 |
| --- | --- | --- |
| counted from, over what the filter leaves | `3 dB`, taking at least `-8 dB` as left | `6 dB`, taking at least `0 dB` as left |
| a frame against a voice, while the reply is heard | up to `2 dB` | up to `6 dB` |
| evidence that silences the reply | `36 dB` | `24 dB` |
| the voice must go on in the silence for | `240 ms` | `100 ms` |
| evidence that interrupts | `40 dB` in all | `40 dB` in all |

A voice is the only way to stop the round box by speaking, so it listens for quieter ones
and lets no sound of up to `0.2 s` through. Two more rules keep its silences rare: a frame in which
the reply jumps up by more than `8 dB` does not speak for a voice (the speaker distorts
hard onsets), and after a silence in which no voice was heard the detector expects more of
the reply for a moment.

**Before that**, or when the box was moved and the filter has to learn again, the round box
goes through three stages. The RLCD 4.2 only learns then.

| Stage | Trigger | Effect |
| --- | --- | --- |
| duck | `13 dB` of evidence, at most `12 dB` per 20 ms frame, each frame counted from `4 dB` over the expected rest | the reply drops `12 dB` (`audio_duck`), back after `800 ms` when nothing more speaks for a voice, after `1300 ms` at the latest |
| silence | `8 dB` over the ducked reply, from a rest that did **not** fall with the duck | the reply runs on in silence (`audio_hush`) until the decision; it can be heard again as soon as nothing speaks for a voice any more |
| interrupt | `28 dB` in all, not before `260 ms` after the duck and `100 ms` after the silence, **and** a voice that is still heard while the reply is silent; or `44 dB` after `340 ms`, when the voice draws breath just then | playback stops, the in-session cancel starts the new turn, and the last `1.2 s` go with it |

Two things protect the answer. The box's own echo keeps its distance to what was
played, whatever that distance is, so it falls with the duck: only a sound that gains
at least `6 dB` on the playback silences the reply. And in the silence there is no echo
left to mistake for a voice. The silence also makes the interruption quick: a loud
vowel of the reply hides a voice even `12 dB` lower and used to take back what the
voice had already shown. It comes only once the reply has started playing, so a noise
in the room never costs its first words. (A voice
that began in a quiet moment of the reply seems to stand far over it; the first loud
ducked frame corrects that distance, down to `KBX_BARGE_GAP_SURE_DB`.) When the
path changes (the box is moved, a hand lies on it) the reply may dip once or twice
until the detector has learned the new distance, but it is not interrupted.

The new turn starts with the filtered sound, so the server hears the person and not
the reply. While the transport is busy the detector keeps reading, so words spoken in
that time travel with the turn too.

Guardrails in `components/kbx_wake/include/barge_in.h`:

- `KBX_BARGE_SETTLE_US` (`300 ms`): nothing is decided right after a reply starts.
- `KBX_BARGE_FLOOR_DBFS` (`-55 dBFS` at the normal microphone level) and
  `KBX_BARGE_ROOM_MARGIN_DB` (`12 dB` over the room): a quiet pause or a fan is not a
  voice. The room is learned between the question and the first word of the reply and in
  the pauses of the reply, never from a microphone that is off (the box closes it for
  its own chime); a reply that starts without that gap is judged by the room before.
- A reply that runs dry between two sentences switches the microphone back to its normal
  level for that moment. A voice that is being confirmed goes on counting through it, and
  a person who already speaks is never taken for the room.
- `KBX_BARGE_WAIT_HOLD_US` (`700 ms`): while the reply is still on its way, only a
  person who goes on talking starts the turn over; a short sound in the room does not.
- A frame with an overdriven microphone, or without a known reference, says nothing.
  Nor does a loud word of the reply after a dip that began in a pause: there is no
  distance to compare it with.
- `KBX_BARGE_REFRACTORY_US` (`2 s`): one barge-in per utterance.
- Nothing acts while the microphone is muted (the observer's mute epoch).
- The RLCD 4.2 keeps its microphone open during its own chime. That runs at the normal
  setting, so those frames count as overdriven: they say nothing and do not count as the
  start of the reply.

`KBX_VOICE_BARGE_IN` (Kconfig, selected by both board profiles) starts the task from
`kombify_main.c`. Without PSRAM for the pre-roll the detector still interrupts, only
the spoken pre-roll is dropped.

## Bench check

There is no constant to calibrate. Check what the box has learned:

1. `KBX barge?` before the first reply: `ready=1 known=1`, `leak=27.0 dB`,
   zeroed counters. `late` counts the frames the detector read too late to know what was
   played; it stays at `0`.
2. Play one long reply, nobody speaking. `leak` falls below `5 dB`, `echo=` names the
   strongest tap of the path (it must lie inside the 96 taps, not at either end), and
   `commits` stays `0`. From the second reply on `ducks` does not grow any more; `hushes`
   may, by a few per minute.
3. `KBX barge trace 20` prints one line per 20 ms: microphone, rest and playback in
   dBFS, `leak`, the evidence, and `V` (voice), `d` (ducked), `b` (frame says nothing).
   Levels only, never audio. On the RLCD 4.2 `KBX aec?` shows the canceller during a
   reply 18 dB (microphone and loopback) below its idle scale. `KBX barge?` counts the stages: `ducks`, `hushes`, `commits`.

## Acceptance on the physical box

1. A reply in a quiet room, no person: never interrupted, `commits=0`.
2. A reply in the same room with a TV or music playing: never interrupted by the
   room, `commits=0`.
3. A person speaking over the reply from 50 cm: playback stops within `600 ms`,
   the new turn hears the words spoken over the reply (pre-roll).
4. Round S3: a sound of up to `0.2 s` (a cough, a door) is at most a short silence of the
   reply, not an interrupt. RLCD 4.2: one loud word may end it.
5. A tap still stops the reply, and the wake word works again as soon as it is over.
   RLCD 4.2: the wake word and "Stop" also work while the reply plays, at every volume.
6. Muted microphone: no barge-in at all.
7. All of this at the box's volume 100 (`KBX codec vol` is not that volume: 100 there is
   32 dB over the box's setting and cuts the sound off in the codec): the box never answers
   its own words. On the RLCD 4.2 step 3 holds where `KBX barge?` shows `voice=yes`.

The same evidence belongs in the candidate acceptance run
(`scripts/candidate-acceptance.mjs`) when the physical box is on the bench.
