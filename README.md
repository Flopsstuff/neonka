# TKB — Teensy Keyboard Bridge for IBM Wheelwriter 6

Interfacing with an IBM Wheelwriter 6 via its **Option Interface** port using a Teensy 4.0.

## Goal

Turn the IBM Wheelwriter 6 into a computer-controlled printer/terminal — send text to print from a computer, and eventually read keystrokes from the typewriter.

## Hardware

| Component | Description |
|---|---|
| IBM Wheelwriter 6 | Electronic daisy wheel typewriter |
| Teensy 4.0 | Microcontroller (ARM Cortex-M7, 600 MHz), S/N 19175250 |
| Cable/adapter | Connection to the Option Interface port on the back of the typewriter |

## Option Interface

The IBM Wheelwriter 6 has an **Option Interface** connector on the back panel — a proprietary serial interface (internal bus) used for communication between the keyboard and the print mechanism. The protocol uses:

- **Signal:** serial data, ~187.5 kbaud (inverted, open-collector)
- **Lines:** Bus (data), +5V, GND
- **Command format:** 3-byte packets (command + parameters)
- **Logic levels:** 5V (Teensy 4.0 is 3.3V — level shifter or resistor divider required)

See [docs/wheelwriter-bus-protocol.md](docs/wheelwriter-bus-protocol.md) for details.

## Project Structure

```
neonka/
├── firmware/             # Teensy firmware (Arduino/PlatformIO)
│   ├── src/main.cpp      # Main source file
│   └── platformio.ini    # PlatformIO configuration
├── scripts/              # Build and utility scripts
├── host/                 # Host-side programs (ask.py — local LLM stand)
├── llm/                  # LLM persona, model evaluation, context notes
├── docs/                 # Wheelwriter protocol documentation
├── hardware/             # Wiring diagrams and pinouts
├── ref/                  # Reference projects (IBM_Wheelwriter_Teletype, wheelwriter-interface)
└── .vscode/              # IDE configuration (tasks, launch, settings)
```

## Development

Set up the environment:

```bash
./scripts/setup.sh
```

Main commands:

```bash
./scripts/build.sh             # Build firmware
./scripts/upload.sh            # Upload to Teensy (automatic reboot)
./scripts/serial.sh [sec]      # Serial reader with auto-reconnect (default 5 sec)
./scripts/compiledb.sh         # Generate compile_commands.json for IDE
```

Cursor/VSCode tasks:

```text
Tasks / Run and Debug:
- Build firmware
- Upload firmware
- Build + Upload firmware
- Monitor serial
- Generate compile_commands.json
```

The default build task in the IDE is set to `Build + Upload firmware`.

If the IDE shows no autocomplete or reports `Arduino.h file not found`, regenerate the compilation database:

```bash
./scripts/compiledb.sh
```

If `clangd` reports false errors like `'stdlib.h' file not found` or random/newlib declaration conflicts, add this to `.vscode/settings.json`:

```json
"clangd.arguments": [
  "--compile-commands-dir=${workspaceFolder}/firmware",
  "--extra-arg=-D__BSD_VISIBLE=0"
]
```

## Heuristic machine (local LLM stand)

The typewriter is meant to answer questions through an offline LLM that plays the "heuristic machine" from the Strugatskys' *Tale of the Troika*. The first step is a terminal stand on the computer; it is not connected to the typewriter yet.

![The stand in a terminal, answering in Latin transliteration](docs/images/heuristic-machine.png)

*A session with `--translit`: questions are typed in Russian, answers come out in Latin letters.*

```bash
./scripts/ask.sh                 # interactive: type a question, Ctrl-D to quit
./scripts/ask.sh "Вопрос?"       # answer the given questions and exit
./scripts/ask.sh --translit      # answers in Latin letters (the print wheel has no Cyrillic)
./scripts/ask.sh --stats < llm/eval/questions.txt   # role test with generation speed
```

The stand (`host/ask.py`, Python standard library only) starts `llama-server` with the model, sends each question together with the persona from `llm/persona/` and stops the server on exit.

### Setup

Two files are needed. Neither is committed to the repository.

**1. The model** — Gemma 3 4B, 4-bit quantization, 2.5 GB. It is published on Hugging Face in [ggml-org/gemma-3-4b-it-GGUF](https://huggingface.co/ggml-org/gemma-3-4b-it-GGUF); the file is `gemma-3-4b-it-Q4_K_M.gguf`. No account is needed. Download it into `llm/models/`:

```bash
mkdir -p llm/models
curl -L --fail -C - -o llm/models/gemma-3-4b-it-Q4_K_M.gguf \
  https://huggingface.co/ggml-org/gemma-3-4b-it-GGUF/resolve/main/gemma-3-4b-it-Q4_K_M.gguf
```

`-C -` resumes an interrupted download when the command is run again. The finished file is 2,489,757,856 bytes. To keep the model elsewhere, put its path in `NEONKA_MODEL`.

**2. `llama-server`** from [llama.cpp](https://github.com/ggml-org/llama.cpp). The stand looks for it in `llm/bin/llama-server`, then on `PATH`; `NEONKA_LLAMA_SERVER` overrides both. Either install a packaged llama.cpp (for example `brew install llama.cpp`) or build it from source and copy `build/bin/llama-server` to `llm/bin/`:

```bash
git clone https://github.com/ggml-org/llama.cpp
cmake -S llama.cpp -B llama.cpp/build -DBUILD_SHARED_LIBS=OFF
cmake --build llama.cpp/build --config Release --target llama-server -j
```

The stand was tested with llama.cpp revision `fd36a77` on an Intel Mac (built with `-DGGML_METAL=OFF`, CPU only).

The model needs about 4 GB of RAM. The first start takes around half a minute while the persona is read into the cache.

Background, model comparison and open questions: [llm/CONTEXT.md](llm/CONTEXT.md) (in Russian).

## Status

Working TTY firmware:
- **Print from computer:** send text over USB serial → typewriter prints it (full ASCII, CR/LF, tab, backspace)
- **Read from typewriter:** bus monitor decodes keystrokes from the typewriter keyboard → echoed to USB serial
- **Reliable bus protocol:** status polling before each command, RX flush to prevent desync, retry on failure
- **4 KB input buffer** with USB drain during bus operations — handles fast typing and text paste

## Documentation

Full project documentation: **[flopsstuff.github.io/neonka](https://flopsstuff.github.io/neonka/)**

## Links

- [PJRC Teensy 4.0](https://www.pjrc.com/store/teensy40.html)
- [Wheelwriter bus protocol (Beihl)](http://www.interlockroc.org/2012/07/02/wheelwriter-speak/)
- [IBM Wheelwriter hack (Hacker's Delight)](https://github.com/acediac/WheelWriter)
