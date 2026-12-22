# A RadioFoundry radio as RadioHead's control head

RadioHead can drive a radio running [RadioFoundry](https://github.com/RadioFoundry/RadioFoundry) firmware, plugged into
the phone by its programming cable. The radio does the RF, its modes and its vocoder; the phone is its control head.
The first target is the **DM-32UV**, whose only computer link is that cable (a USB serial adapter at 115200 baud).

| | DMR | FM |
|---|---|---|
| Choose a channel, a zone, the VFO | yes | yes |
| Talk target (talkgroup or private call) | yes | |
| Power, squelch, monitor, signal, battery | yes | yes |
| Hear what the radio hears, on the phone | yes | yes, with a firmware that has FM audio for the radio's board |
| Talk through the radio (Mute) | yes, to the channel's talk target | yes, with the same |

Audio needs RadioFoundry's USRP over ADPCM ([pull request 1402](https://github.com/RadioFoundry/RadioFoundry/pull/1402),
merged), **built into the radio's firmware**: on the DM-32UV and the other HR_C7000 radios it is off by default, for
RAM, and on with `make BOARD=dm32 CONFIG_NET_USRP=y` or the web installer's Custom build. A firmware without it says
`usrp.built=0`; RadioHead asks once the link is up, still controls the radio, logs that the audio stays on the radio, and
refuses PTT in every mode at once ("Audio stays on the radio"), as the radio would take nothing it sent. The radio is
then heard on its own speaker. FM audio also needs the board's FM audio tap
(RadioFoundry's usb-audio.md 9.1). The DM-32UV's (its HR_C7000's prompt FIFO out, its receive copy in) is a draft
on top of that pull request, not yet tried on a radio. A firmware without it refuses FM from the cable and counts it
(`usrp.refused`). RadioHead lets the radio decide: on FM it keys as on DMR, looks once at the radio's `usrp` view 400 ms
in (a radio that took the audio answers nothing while it transmits, one that refused it answers that it isn't), and
on a refusal unkeys and says "FM audio stays on the radio". It then refuses PTT on FM at once until it links again.

The radios without a PCM stream of their own, such as the AT-D578UV, are the other way round since RadioFoundry
[pull request 2062](https://github.com/RadioFoundry/RadioFoundry/pull/2062): their DMR modem keeps the voice, so USRP
carries FM both ways, and DMR from the cable is refused while DMR heard is silent there. Such a radio says so in its
view (`dmr.modem_voice` 1): RadioHead logs it once linked and refuses PTT on DMR at once ("DMR audio stays on the radio"),
while FM talks. A refusal is the mode's it was sent in, so a radio that refuses DMR without saying so is refused on
DMR from then on, not on FM.

## The code plug

The radio is a device whose module is `rfoundry`, found by its cable's USB ids, as the DVstick is:

```json
{ "id": "radiohead", "name": "DM-32UV", "module": "rfoundry", "connection": { "type": "usb", "vid": 6790, "pid": 29987 } }
```

6790:29987 is a CH340 (1a86:7523), the usual DM-32UV cable; an FTDI or CP210x cable has its own ids, and `product`
narrows it to part of the adapter's name. The radio needs a DMR ID in its own codeplug: without one it gives no
addresses on its link (RadioFoundry's ppp.md 3), and RadioHead says "the radio has no DMR ID". With a radio in the code
plug and no channel used before, RadioHead starts on it.

## On the phone

| Key | |
|---|---|
| Up, Down | the radio's previous or next channel (in the VFO, its frequency by a step) |
| Left, Right | the previous or next zone |
| digits, then # | that channel in the zone, as the radio numbers them |
| digits with * as the point, then # | the VFO: `145*525#` is 145.525 MHz |
| OK | the talkgroup screen (DMR), as for DMR over IP |
| Mute | talk (DMR) |
| Menu | power, squelch, monitor; Reconnect links again |

## How it works

Everything is in the app, over the serial port the shell hands it (`rfoundry.c`, `rfppp.c`), written from
RadioFoundry's specifications:

1. **The debug link on the cable** (debuglink.md): VERSION, so RadioHead knows it is a RadioFoundry radio and which.
2. **PPP on the same cable** (ppp.md: RFC 1662 framing, LCP, IPCP). The radio is 12.*DMR ID*, the phone 13.*DMR ID*.
   No kernel PPP: the phone's kernel has none, and an app could not use it.
3. **The debug link over UDP 3334**: the radio's view (GET_VIEW: the core section once a second, less while audio
   flows; its talk target, the call heard, the battery) and its requests (RADIO: channel, zone, VFO, power, squelch,
   monitor, talk target). Over UDP it is the serial port's byte stream: a reply longer than 512 bytes comes in more
   than one datagram. Nothing is asked while the phone transmits but the one look below: the radio answers nothing then.
4. **USRP over UDP** (usb-audio.md 9.1, usrp-adpcm.md 5): what the radio hears, as IMA ADPCM frames with keyup while
   it hears it, in any mode; the phone's speech, as ADPCM frames with keyup, keys it, DMR or FM. During a
   transmission, one GET_VIEW of the `usrp` section (18): `usrp.keyed` 1 with `usrp.tx` 0 is a refusal, in the mode
   the transmission was keyed in. A radio that took the frames answers nothing, and the request lapses.

The link to the radio is checked as the DVstick's is: a radio that stops answering, hangs up or is unplugged is
shown, and RadioHead links again when it comes back.

## Testing

- `make check` runs `tests/test_rfoundry.c`: the ADPCM frame against usrp-adpcm.md's test vectors, the checksums,
  PPP end to end, and the link against **the stand-in radio** (`tools/rfradio`), a DM-32UV on a pseudo-terminal
  answering as RadioFoundry's specifications say. The simulator scripts `tests/net/rfoundry.script` and
  `rfoundry-t46.script` run the app with it: channels, zones, VFO, talk target, a call heard, talking (the stand-in
  checks what it gets), FM refused by a radio without FM audio and then refused at once, the radio hanging up, and
  FM taken by one with it (the stand-in's `-f`, or `fm accept`), a firmware without USRP (`usrp off`), and a radio
  whose DMR modem keeps the voice (`modem on`, saying so in its view; `modem unsaid`, refusing DMR without saying so).
- **The real firmware, in [DM32EMU](https://github.com/SarahRoseLives/DM32EMU)**: an emulator of the DM-32UV that
  runs RadioFoundry's image, its programming cable a terminal. Not part of `make check`, as it needs both:

  ```
  make BOARD=dm32 CONFIG_NET_USRP=y   # in RadioFoundry (its C-SKY toolchain image: tools/docker/csky-toolchain/run.sh)
  dm32emu build/dm32/rfoundry_dm32.bin --uart-pty --steps 1000000000000     # prints: uart pty: /dev/pts/N
  tools/rfemu_setid.py /dev/pts/N setid 2345678     # a DMR ID, on the radio, as its owner would set one
  RFEMU_PTY=/dev/pts/N ONLY=rfoundry-emu make check-net
  ```

  RadioFoundry's default build (`make BOARD=dm32`, no USRP) has its own script: `RFEMU_USRP=0
  ONLY=rfoundry-emu-nousrp`, which checks RadioHead controls it, says the audio stays on the radio and refuses PTT.

  The emulator has no DMR vocoder (its codec comes from a radio's own backup), so it checks everything but DMR
  speech: the link, the view, the requests, USRP framing (its `usrp` view section counts our frames), and an FM
  transmission, refused or taken as the firmware has FM audio or not. Taken, the radio's own view says so once the
  app has let the cable go (RadioFoundry's `tools/rfoundry_debug.py`): `usrp.refused` 0, `mux.fm_pulls` and
  `board.inject_chunks` risen. The emulator doesn't model the HR_C7000's FM audio, so what goes on air, and what
  comes back from the receiver, wants a radio and an SDR.
- **`tools/rfcheck PORT [STEP...]`**, built for the phone too (`build/arm/tools/rfcheck`): the link alone, printing
  what the radio says and does, for a real radio on the phone's USB socket, the emulator or the stand-in.
