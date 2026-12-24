# Online multiplayer

Work in progress. **Step 1 (this version)**: players connect to a server, and
everybody sees who joins and leaves. Nothing else changes in the game yet:
players do not see each other on the map.

Planned: seeing each other walk (with followers), trades and versus battles,
co-op trainer battles, then 3 and 4 players.

## Play

One person runs the server, `hgmp_server.exe`. It needs no ROM and can run on
the same computer as the game.

```
hgmp_server.exe --password OURPASSWORD
```

(`--port N` changes the port, 7820 by default. Without `--password` it asks.)

Then each player, in the game: **F6**, type a name, the server address and the
password, **Enter**. Tab or the arrows change line, Ctrl+V pastes, Esc or F6
closes the panel. The game keeps running behind it. When connected, F6 shows
who is online.

To avoid typing them each time, fill in `config.ini`:

```
[multiplayer]
name = Red
address = 203.0.113.7
password = OURPASSWORD
```

(The game never changes `config.ini`. If yours was written by an older version,
add these lines at the end.) Or connect at start-up:

```
pokeheartgold.exe --connect 203.0.113.7 --password OURPASSWORD --name Red
```

Which address to give:

| The server runs on | Address |
|---|---|
| the same computer | `127.0.0.1` |
| the same home network | the local address shown by `ipconfig` (`192.168.…`) |
| the internet | the public address of the server's router, which must forward **TCP port 7820** to the server's computer |

If the router cannot forward ports, a virtual network (Tailscale, ZeroTier…)
does the job: use the address it gives to the server's computer. The first time,
Windows asks whether the server may use the network: allow it.

Another port: `address:port`, or `[address]:port` for IPv6.

Everybody must run the **same version**, shown at the bottom of the F6 panel. It
is computed from the C source code, so two people who built the same commit have
the same one, and any change to the code gives a new one. The first player in
decides which version the server accepts, until everybody has left. ROM language
and `mods/` are not compared.

The password itself is never sent (HMAC-SHA256 of a random challenge), but the
rest of the connection is not encrypted. Do not reuse a password that protects
something else.

## Test

Two games on one computer need two saves:

```
hgmp_server.exe --password test123
pokeheartgold.exe --save red.bin  --name Red  --connect 127.0.0.1 --password test123
pokeheartgold.exe --save blue.bin --name Blue --connect 127.0.0.1 --password test123
```

`PHG_TEST_MP_VERSION=other` (environment) makes a game claim another version, to
see it refused.

Automatic test, without a ROM: `ctest --test-dir build-clang -R mp_test --output-on-failure`
(after building the targets `hgmp_server` and `phg_mp_testclient`).

## Code

| File (`src/platform_pc/mp/`) | Role |
|---|---|
| `mp_common.h`, `.c` | protocol (documented in the header), sockets, password proof; shared by both sides |
| `mp_server.c` | the server: one thread, one `select()` loop |
| `mp_client.h`, `.c` | the game's connection, in its own thread; the game reads events with `mp_client_poll()` |
| `mp_ui.h`, `.c` | messages and F6 panel, drawn over the top screen in `pc_gfx_present()` |

`MP_PROTOCOL` must be raised whenever a message changes.
