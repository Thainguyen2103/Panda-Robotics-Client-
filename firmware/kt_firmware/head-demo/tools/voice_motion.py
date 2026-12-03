"""Match complete Vietnamese movement commands from a finalized transcript."""

import re
import unicodedata


COMMANDS = {
    "tien toi": "run", "di toi": "run", "tien len": "run", "tien ve phia truoc": "run",
    "di lui": "back", "lui lai": "back",
    "re trai": "left", "re phai": "right",
    "xoay quanh": "spin", "xoay mot vong": "spin",
    "chay di": "roam", "dung": "stop", "dung lai": "stop",
}


def movement_command(transcript):
    text = unicodedata.normalize("NFD", transcript.casefold().replace("đ", "d"))
    text = "".join(char for char in text if not unicodedata.combining(char))
    words = re.findall(r"\w+", text)
    if words[:2] in (["hey", "moon"], ["moon", "oi"]):
        words = words[2:]
    elif words[:1] == ["moon"]:
        words = words[1:]
    return COMMANDS.get(" ".join(words))
