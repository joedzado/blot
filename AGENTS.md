# blot for agents

Photo frame: `blot` (panel CLI and slideshow, C++17, `src/`) and `blot-web` (Revet app, `web/`), for a
Pi with the Inky Impression 13.3". What it does and how a draw works: `README.md`.

- Nothing of one household goes in this repo: no host names, accounts or addresses. The Pi's
  `user@host` comes from `.blot-host` (not in git) or `BLOT_HOST`; the service account is whoever
  deploys; the firewall's proxy address is a placeholder.
- Commit, push, check it landed.
- Build and ship: `./deploy.sh` (cross-compiles with zig, keeps `blot.prev` and `blot-web.prev` on
  the Pi). Check `step=done` in `/var/lib/blot/progress` first: a deploy restarts both services.
- Pixels are a contract. Any change to `src/image.cpp` must pass `make test` and
  `tests/perf/pi.sh parity` (runs on the Pi). A change meant to alter the picture: raise
  `RENDER_VERSION` in `src/main.cpp` (stored renders are then made again) and rewrite
  `tests/perf/golden.txt` with `pi.sh parity --write`.
- Plain loops and NEON loops must agree: fused multiply-adds are spelled `std::fma` because the
  compiler fuses `r += p * k` in some builds and not others.
- `src/settings.cpp` and `.h` are also compiled into the web page; `revet tidy` would rewrite them
  (they are fenced with `NOLINTBEGIN`). Do not run `clang-format` on `src/` or `tests/`: no style
  file, it reformats everything.
- Panel timing was tested on the hardware (10 ms command wait, wait for BUSY). Changing
  `src/panel.cpp` needs a test draw and someone to look at the frame.
- Perf work: `perfgate` with `perf.toml`; benchmarks run on the Pi over ssh, so the build machine's
  load does not matter, but a sleeping laptop does.
