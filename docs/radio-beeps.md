# Radio beeps

Radio Beeps Off is an optional mod for the US BCUS98125 1.04 game data.
From the port folder, run:

```sh
python3 tools/make_radio_beep_mod.py \
  game/dev_hdd0/game/BCUS98125_INSTALL/USRDIR/cache/psarc/install1/infamous1.psarc_s
```

You can also pass an extracted `common_sound.xpps`. The script checks the asset's SHA-256 before it writes anything. It creates five four-byte patches in `mods/RadioBeepsOff`. Use the Mods menu to turn Radio Beeps Off on or off and restart the game to apply the change.

## Wwise routes

The beep is embedded Vorbis media **36519968** (176 ms) in Wwise v53 `core.bnk` (**0xE1C5A72C**), inside `common_sound.xpps`. The same decoded waveform occurs before and after the first Kuo radio exchange in the opening mission. Two captures of that exchange match the voice file `english.psarc:/dialogue/m_jbi_01_kuo.ogg`; the beep starts before the decoded voice clip.

| Event | Play action | Sequence | Beep sound |
| --- | --- | --- | --- |
| 892871344 | 260194094 | 654676428 | 803239686 |
| 1583645591 | 115241181 | 7347718 | 730489221 |
| 1952355896 | 689712308 | 1072714516 | 324260890 |
| 3006944601 | 356106656 | 607531037 | 610355689 |
| 1657778968 | 7169041 | 994987168 | 795608904 |

The sequences place the same media before a switch container, after it, or on both sides. The first three routes share actor mixer 275316203. The last two use actor mixer 744804858. These are all five sound nodes that reference the media in this copy of the core bank. The recording identifies the media in the opening exchange. The event IDs above come from the bank graph.

The patch sets Volume on the five beep sound nodes to the Wwise gain floor, leaving the sequence timing, switch containers, dialogue assets and mixer gains intact. To replace the beep instead, a compatible Wwise v53 source and validation of the intended routes would be needed.

## Validation

Compared PCM captures of the same opening call on the US 1.04 build.
Normalized waveform correlation against the decoded beep dropped from
0.976 to 0.128 at opening and from 0.994 to 0.083 at closing (absolute
peak in each window). The same Kuo voice reference matched the baseline
and patched capture at 0.791 and 0.789. The player also heard the line
and other effects in the patched session.

The runtime trial used a local copy of the asset with just those five
gains changed. Applying the five files emitted by the generator
produced exactly the same asset byte for byte. The verified gameplay
case is the opening call.
