#!/usr/bin/env python3
"""Keep the stock GUIs' list and edit scroll bars on PREY.exe's art and draw rule."""

import os
import struct
import zipfile
from pathlib import Path

from async_drop_client_contract import function_body

ROOT = Path(__file__).resolve().parents[2]
# PREY's own rail and thumb. The repository does not carry retail art; the
# user's pak_data.pk4 (or pak000-pak004) supplies them.
RETAIL_ART = ("guis/assets/scrollbarv.tga", "guis/assets/scrollbar_thumb.tga")


def read(relative: str) -> str:
    return (ROOT / relative).read_text(encoding="latin-1")


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def retail_tga_sizes() -> dict[str, tuple[int, int]] | None:
    """The retail art's sizes, from the pk4s in OPENPR06_RETAIL_BASE (a retail
    base directory), or None when it is not set."""
    base = os.environ.get("OPENPR06_RETAIL_BASE")
    if not base:
        return None
    sizes: dict[str, tuple[int, int]] = {}
    for pk4 in sorted(Path(base).glob("*.pk4")):
        with zipfile.ZipFile(pk4) as archive:
            for info in archive.infolist():
                name = info.filename.replace("\\", "/").lower()
                if name not in RETAIL_ART:
                    continue
                try:
                    header = archive.open(info).read(16)
                except zipfile.BadZipFile:
                    # Retail local headers spell the path with backslashes.
                    info.orig_filename = info.orig_filename.replace("/", "\\")
                    header = archive.open(info).read(16)
                sizes[name] = struct.unpack("<HH", header[12:16])
    return sizes


def main() -> None:
    # PREY.exe's idListWindow and idEditWindow::InitScroller name these; the
    # Quake 4 names (gfx/guis/scrollbar*) exist in no PREY pack.
    for window in ("ListWindow", "EditWindow"):
        body = function_body(read(f"src/ui/{window}.cpp"), f"void id{window}::InitScroller")
        for name in ("scrollbarv", "scrollbarh", "scrollbar_thumb"):
            require(f'"guis/assets/{name}.tga"' in body, f"id{window}::InitScroller must use guis/assets/{name}.tga")
    for relative in ("src/ui/ListWindow.cpp", "src/ui/EditWindow.cpp", "src/ui/DeviceContext.cpp", "src/renderer/ImageManager.cpp"):
        require("gfx/guis/scrollbar" not in read(relative), f"{relative} still names Quake 4's scroll bar art")

    # The scroller is as wide as its rail image (sizeBias); the stock GUIs put
    # 16 u caps at its ends, so wider art would need fitting in InitScroller.
    # Checked against the retail art when OPENPR06_RETAIL_BASE names it.
    sizes = retail_tga_sizes()
    if sizes is None:
        print("stock scroll bar contract: retail art not checked (set OPENPR06_RETAIL_BASE)")
    else:
        for name in RETAIL_ART:
            require(name in sizes, f"{name} is not in the retail pk4s under OPENPR06_RETAIL_BASE")
            width, _ = sizes[name]
            require(width == 16, f"{name} is {width} texels wide; the scroller expects 16")

    # PREY.exe (idSliderWindow::Draw and DrawBackground) still draws a slider
    # with an empty range when it is at least 50 u tall: a list that fits shows
    # its rail with the thumb filling it.
    slider = read("src/ui/SliderWindow.cpp")
    require("static const float SLIDER_EMPTY_RANGE_MIN_HEIGHT = 50.0f;" in slider, "the empty-range height must be 50 u")
    for signature in ("void idSliderWindow::Draw(", "void idSliderWindow::DrawBackground("):
        body = function_body(slider, signature)
        require("drawRect.h < SLIDER_EMPTY_RANGE_MIN_HEIGHT" in body, f"{signature} must draw a tall slider with an empty range")

    # That rule draws any edit field's scroller once it is 50 u tall. No stock
    # editDef is; the engine's chat control (idChatWindow, 640x480 over the
    # multiplayer HUD and the chat line) is, and scrolls its own history, so
    # it drops the scroller before PostParse's InitScroller can draw it.
    edit = read("src/ui/EditWindow.cpp")
    drop = function_body(edit, "void idEditWindow::DropScroller(")
    require("RemoveChild( scroller )" in drop and "scroller = NULL;" in drop,
            "idEditWindow::DropScroller must remove and forget the scroller")
    require("scroller != NULL" in function_body(edit, "void idEditWindow::InitScroller"),
            "idEditWindow::InitScroller must do nothing once the scroller is dropped")
    chat = function_body(read("src/ui/ChatWindow.cpp"), "idChatWindow::idChatWindow(")
    require(chat.find("DropScroller();") > chat.find("Parse(&parser);") >= 0,
            "idChatWindow must drop its scroller after parsing its definition")

    # PREY ships no scrollbarh; it is a known missing retail image, not a warning.
    require('"guis/assets/scrollbarh",' in read("src/renderer/Image_load.cpp"), "guis/assets/scrollbarh must be a known missing retail image")

    print("stock scroll bar contract: PASS")


if __name__ == "__main__":
    main()
