# Music+

An AuroraOS app (C SDK) for the network places that AuroraOS's **Music Player** overlay plays
(L + Up + START), and for bringing music from them onto the 3DS's SD card.

- **Find on this network**: Music+ asks the network (NetBIOS name service) for Windows PCs and
  lists the ones that answer, by name. Pick one, type its user name (`PC\name`, or a Microsoft
  account's email) and password on the on-screen keyboard, and its shared folders are listed
  (srvsvc's NetrShareEnum over the PC's IPC$). Pick one to add it as a place.
- **Add by hand**: a form for a place's name, folder (`\\PC\Share\Folder` or an HTTP folder),
  user and password, each typed on the on-screen keyboard (tap the keys, or the D-pad and A;
  B deletes, Y is shift, START is done, SELECT cancels; passwords show as dots).
- **Add over LAN**: Music+ shows a web address and a code. Open the address on a laptop or phone
  on the same Wi-Fi, type the code, and fill in a shared folder: for example
  `\\192.168.1.20\Music`, with that PC's user and password. The place is saved to
  `SD:/Aurora/Network.txt` and shows up at once, in Music+ and in the Music Player. The page is
  hosted only while that screen is open; **B** stops it.
- **Songs from the laptop**: the same page sends MP3, WAV and AAF files from the device you have
  it open on. Type the code, pick a folder name (`Uploads` if left empty) and the files: they go
  to `SD:/Music/<folder>/`, one after another, and the 3DS shows each one coming in. A song cut
  off on the way (or stopped with **B**) leaves nothing behind; one with the same name is
  replaced.
- **A place** opens its folders. **A** on a song downloads it, and **X** downloads every song in
  the folder shown. Songs go to `SD:/Music/<Place>/...`, in the same folders as on the share. A
  download that was cut off carries on next time, and a song that is already there is skipped.
- **Y** removes a place. Songs already downloaded stay.

Network places are Windows/Samba shares (SMB 2.0.2/2.1, NTLMv2 sign-in) and HTTP folder
listings. A share that requires SMB signing is refused, with the reason shown. A drive letter
such as `Z:` exists only on that PC: give its network address instead, which File Explorer shows
beside the drive letter.

Music, WAV and AAF files are listed and downloaded (`.mp3`, `.wav`, `.aaf`); other files are left
out.

## Building

Needs devkitARM and AuroraOS's C SDK (`sdk/aurcc.py` in the AuroraOS repository):

```
python <AuroraOS>/sdk/aurcc.py build src -o Music+.bin
```

Copy `Music+.bin` to `SD:/Aurora/Apps/C/`. To publish it on aShop, upload the `.bin` at
account.aurora3ds.xyz/developer.

## How it works

- `src/main.c`: the screens.
- `src/lanpage.c`: the Add over LAN page. It uses HTTP/1.0 on port 5850, one connection at a time,
  and the form needs the code shown on the 3DS. Five wrong codes in a row pick a new one. Songs
  come as `POST /upload?code=..&folder=..&name=..` with the file as the body (after a
  `GET /check?code=..`), written 32 KB at a time to `<song>.part` and renamed once whole, so a
  song of any size fits. File and folder names lose anything FAT refuses (`/ \ : * ? " < > |`)
  and trailing dots, so they stay inside `SD:/Music`. A song that is refused is still read to
  its end before the answer, so the browser sees why.
- `src/kbd.c`: the on-screen keyboard.
- `src/disco.c`: finding Windows PCs: a NetBIOS name query and node status query for `*` as
  broadcasts on UDP 137, then a node status query to each PC that answered without a name.
- `src/places.c`: reads and changes `Network.txt`, writing it to `Network.txt.new` first.
- `src/download.c`: downloads in 64 KB pieces into `<song>.part`, renamed once whole.
- `src/netfiles.c`, `src/netsmb.c`: AuroraOS's own network place code (from `src/os/` in the
  AuroraOS repository), copied with the changes an app needs, each listed at the top of the file.

Apps reach the network through the SDK's runtime, which links AuroraOS's own network code. The
SDK's sockets cannot listen for a connection, so Music+ uses the core's two TCP channels directly
(`src/osnet.h`): channel 0 to the places, channel 1 for the Add over LAN page. That needs an
AuroraOS whose ARM11 core is 127 or later (Beta 7 and later).

## Tests (on a PC)

`tests/` builds the real code for Windows with zig (`python -m ziglang cc -target
x86-windows-gnu`):

- **`test_mp`** (103 checks) uses real sockets on 127.0.0.1:
  - folder addresses, names, and saving and removing places, the file's limits included;
  - the Add over LAN page, through an HTTP client: codes, errors, a place that lists at once,
    form escaping, idle connections, listening again, stopping;
  - songs sent from the laptop: a 3 MB one byte for byte, replacing one, the default folder,
    wrong codes (answered only after the rest of the song), other files, empty ones, names and
    folders with `../`, `..\`, `:` and `?`, a song cut off half way and one stopped with B (no
    `.part` left);
  - downloads from a local SMB server (impacket, made-up account) and an HTTP folder, compared
    byte for byte, including resuming a `.part`.
- **`test_ui`** (32 checks) runs the real screens with the SDK's drawing and buttons standing in.
  It goes through a whole session (Add over LAN with a laptop thread saving a place and sending
  a song, browsing, downloading, removing) and records screenshots, which `render.py` draws.

The page's own script was also run in a browser against the real `lanpage.c` on 127.0.0.1: a
wrong code stops it before anything is sent, and two songs (one with a non-ASCII name) arrived
byte for byte while a `.jpg` was refused.

Not tested on a console yet.

## Licence

GPL-3.0, as AuroraOS, whose code it includes (`LICENSE`).
