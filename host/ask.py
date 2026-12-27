#!/usr/bin/env python3
"""Terminal stand for the "heuristic machine": type a question, get a short answer in character.

Starts a local llama-server with Gemma 3 4B (unless one is already listening), sends every
question together with the persona from llm/persona/ and prints the answer as it is generated.
Questions are independent of each other: the machine keeps no history, as in the book.

Run it through ./scripts/ask.sh:
  ask.sh                     interactive; Ctrl-C stops an answer, Ctrl-D quits
  ask.sh "Вопрос?" ...       answer the given questions and exit
  ask.sh < questions.txt     one question per line
Options: --translit prints answers in Latin letters, --stats shows generation speed.

Environment overrides: NEONKA_MODEL, NEONKA_LLAMA_SERVER, NEONKA_LLM_PORT.
Python standard library only.
"""
import argparse
import http.client
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import threading
import time
import unicodedata
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
PERSONA = ROOT / "llm" / "persona"
MODEL_NAME = "gemma-3-4b-it-Q4_K_M.gguf"
MODEL_URL = "https://huggingface.co/ggml-org/gemma-3-4b-it-GGUF/resolve/main/" + MODEL_NAME
MODEL = pathlib.Path(os.environ.get("NEONKA_MODEL") or ROOT / "llm" / "models" / MODEL_NAME)
LOCAL_SERVER = ROOT / "llm" / "bin" / "llama-server"
PORT = int(os.environ.get("NEONKA_LLM_PORT") or 8642)
URL = f"http://127.0.0.1:{PORT}"
LOG = ROOT / "llm" / "server.log"

# Generation settings (see llm/CONTEXT.md). Answers are three short phrases, 25-45 tokens.
TEMPERATURE = 0.3
MAX_TOKENS = 96
CONTEXT_SIZE = 2048  # the persona takes under 1000 tokens

# Transliteration for --translit: the typewriter's print wheel has no Cyrillic letters.
TRANSLIT = {
    "а": "a", "б": "b", "в": "v", "г": "g", "д": "d", "е": "e", "ё": "yo", "ж": "zh", "з": "z", "и": "i",
    "й": "y", "к": "k", "л": "l", "м": "m", "н": "n", "о": "o", "п": "p", "р": "r", "с": "s", "т": "t",
    "у": "u", "ф": "f", "х": "h", "ц": "ts", "ч": "ch", "ш": "sh", "щ": "shch", "ъ": "", "ы": "y", "ь": "",
    "э": "e", "ю": "yu", "я": "ya",
    "і": "i", "ї": "yi", "є": "ye", "ґ": "g",  # the model sometimes slips into Ukrainian letters
}
PUNCTUATION = {"«": '"', "»": '"', "„": '"', "“": '"', "”": '"', "’": "'", "—": "-", "–": "-", "…": "...", "№": "No."}

# Talk to the local server directly even if a proxy is configured in the environment.
HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}))
HTTP_ERRORS = (OSError, http.client.HTTPException)

server = None  # the llama-server process, if this script started it


def say(text="", end="\n"):
    """Status messages go to stderr, so stdout carries only questions and answers."""
    sys.stderr.write(text + end)
    sys.stderr.flush()


def persona_messages():
    """System prompt followed by the example question/answer pairs as dialogue turns."""
    messages = [{"role": "system", "content": (PERSONA / "system.txt").read_text(encoding="utf-8").strip()}]
    for line in (PERSONA / "examples.tsv").read_text(encoding="utf-8").splitlines():
        question, tab, answer = line.partition("\t")
        if tab:
            messages.append({"role": "user", "content": question.strip()})
            messages.append({"role": "assistant", "content": answer.strip()})
    return messages


def ask(question, max_tokens=MAX_TOKENS, on_text=None):
    """Sends one question. Returns (answer, timings reported by the server)."""
    body = {
        "messages": persona_messages() + [{"role": "user", "content": question}],
        "temperature": TEMPERATURE,
        "max_tokens": max_tokens,
        "cache_prompt": True,  # the server evaluates the persona once and reuses it
        "stream": True,
    }
    request = urllib.request.Request(
        URL + "/v1/chat/completions", json.dumps(body).encode("utf-8"), {"Content-Type": "application/json"}
    )
    answer, timings = "", {}
    with HTTP.open(request, timeout=600) as response:
        for raw in response:
            line = raw.decode("utf-8").strip()
            if not line.startswith("data:"):
                continue
            payload = line[5:].strip()
            if payload == "[DONE]":
                break
            event = json.loads(payload)
            timings = event.get("timings") or timings
            for choice in event.get("choices", []):
                text = (choice.get("delta") or {}).get("content")
                if not text:
                    continue
                text = text.replace("\n", " ")  # the machine answers in one line
                if not answer:
                    text = text.lstrip()
                answer += text
                if on_text and text:
                    on_text(text)
    return answer.strip(), timings


class Transliterator:
    """Turns a stream of text into plain ASCII, Cyrillic letters into Latin ones.

    Works on a stream because the answer arrives in pieces; one character is held back,
    since a letter may depend on its neighbours ("ый" is written "iy", "е" after a vowel "ye").
    """

    def __init__(self):
        self.before = self.held = ""

    def feed(self, text):
        out = []
        for char in text:
            if self.held:
                out.append(self.convert(self.before, self.held, char))
                self.before = self.held
            self.held = char
        return "".join(out)

    def flush(self):
        out = self.convert(self.before, self.held, "") if self.held else ""
        self.before = self.held = ""
        return out

    @staticmethod
    def convert(before, char, after):
        low = char.lower()
        if low in TRANSLIT:
            latin = TRANSLIT[low]
            if low == "е" and before and before.lower() in "аеёиоуыэюяъь":
                latin = "ye"
            elif low == "ы" and after.lower() == "й":
                latin = "i"
            if char != low:
                shouting = after.isupper() or (before.isupper() and not after.isalpha())
                latin = latin.upper() if shouting else latin.capitalize()
            return latin
        if char in PUNCTUATION:
            return PUNCTUATION[char]
        if ord(char) < 128:
            return char
        return unicodedata.normalize("NFKD", char).encode("ascii", "ignore").decode("ascii") or "?"


def transliterate(text):
    converter = Transliterator()
    return converter.feed(text) + converter.flush()


def healthy():
    try:
        with HTTP.open(URL + "/health", timeout=2) as response:
            return response.status == 200
    except HTTP_ERRORS:
        return False


def log_tail(lines=15):
    try:
        return "\n".join(LOG.read_text(encoding="utf-8", errors="replace").splitlines()[-lines:])
    except OSError:
        return ""


def start_server():
    """Makes sure a llama-server is answering on URL, starting one if needed."""
    global server
    if healthy():
        say(f"llama-server на порту {PORT} уже запущен, использую его.")
        return
    binary = os.environ.get("NEONKA_LLAMA_SERVER") or (
        str(LOCAL_SERVER) if LOCAL_SERVER.exists() else shutil.which("llama-server")
    )
    if not binary or not os.access(binary, os.X_OK):
        sys.exit(f"Не найден llama-server. Положите его в {LOCAL_SERVER} или укажите путь в NEONKA_LLAMA_SERVER.")
    if not MODEL.is_file():
        sys.exit(f"Не найдена модель {MODEL}.\nСкачать (2,5 ГБ): {MODEL_URL}\nИли укажите путь в NEONKA_MODEL.")

    command = [binary, "-m", str(MODEL), "--host", "127.0.0.1", "--port", str(PORT),
               "-c", str(CONTEXT_SIZE), "-np", "1"]
    with open(LOG, "wb") as log:
        # Own session: Ctrl-C in the terminal must stop an answer, not the server.
        server = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                  start_new_session=True)
    say("Включаю машину", end="")
    deadline = time.monotonic() + 600
    while not healthy():
        if server.poll() is not None:
            say()
            sys.exit(f"llama-server не запустился (код {server.returncode}). Конец {LOG}:\n{log_tail()}")
        if time.monotonic() > deadline:
            say()
            sys.exit(f"llama-server не ответил за 10 минут, см. {LOG}")
        say(".", end="")
        time.sleep(0.5)
    # Read the persona into the cache before the first real question (about 900 tokens, slow on a CPU).
    warmup = threading.Thread(target=ask, args=("Готова?", 1), daemon=True)
    warmup.start()
    while warmup.is_alive():
        say(".", end="")
        warmup.join(0.5)
    say()


def stop_server():
    global server
    if server is None:
        return
    if server.poll() is None:
        server.terminate()
        try:
            server.wait(timeout=10)
        except subprocess.TimeoutExpired:
            server.kill()
            server.wait()
    server = None


def answer(question, stats=False, echo=False, translit=False):
    if echo:
        print(question)
    converter = Transliterator() if translit else None

    def show(text):
        sys.stdout.write(converter.feed(text) if converter else text)
        sys.stdout.flush()

    started = time.monotonic()
    try:
        _, timings = ask(question, on_text=show)
    except HTTP_ERRORS as error:
        print(f"[нет связи с llama-server: {error}]")
        if server is not None and server.poll() is not None:
            sys.exit(f"llama-server завершился (код {server.returncode}), см. {LOG}")
        return
    print(converter.flush() if converter else "")
    if stats and timings.get("predicted_per_second"):
        say(f"[{timings.get('predicted_n')} ток., {timings['predicted_per_second']:.1f} ток/с, "
            f"всего {time.monotonic() - started:.1f} с]")
    if echo:
        print()  # blank line between question/answer pairs


def interactive(stats, translit):
    try:
        import readline  # noqa: F401  (line editing and history for input())
    except ImportError:
        pass
    say("Эвристическая машина включена. Задавайте вопросы; Ctrl-C прерывает ответ, Ctrl-D выключает.")
    while True:
        print()
        try:
            question = input().strip()
        except EOFError:
            print()
            return
        if not question:
            continue
        try:
            answer(question, stats, translit=translit)
        except KeyboardInterrupt:
            print(" [прервано]")


def terminate(signum, frame):
    sys.exit(128 + signum)


def main():
    parser = argparse.ArgumentParser(description="Ask the heuristic machine (local LLM stand).")
    parser.add_argument("questions", nargs="*", help="questions to answer; without them the stand is interactive")
    parser.add_argument("--translit", action="store_true",
                        help="print answers in Latin letters (the print wheel has no Cyrillic)")
    parser.add_argument("--stats", action="store_true", help="show generation speed after each answer")
    args = parser.parse_args()

    sys.stdout.reconfigure(line_buffering=True)  # keep answers and stats in order when piped
    signal.signal(signal.SIGTERM, terminate)
    signal.signal(signal.SIGHUP, terminate)
    try:
        start_server()
        if args.questions:
            for question in args.questions:
                answer(question, args.stats, echo=True, translit=args.translit)
        elif sys.stdin.isatty():
            interactive(args.stats, args.translit)
        else:
            for line in sys.stdin:
                if line.strip():
                    answer(line.strip(), args.stats, echo=True, translit=args.translit)
    except KeyboardInterrupt:
        say()
    finally:
        stop_server()


if __name__ == "__main__":
    main()
