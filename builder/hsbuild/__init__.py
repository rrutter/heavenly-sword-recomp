"""hsbuild -- turn a player's own copy of Heavenly Sword (US disc BCUS98132, European disc BCES00078, Asian
disc BCAS20016 or Japanese disc BCJS30016) into a native build.

Pipeline (each step resumable, see steps.py):
  scan     what did the player give us (disc folder, ISO, encrypted or not), and is it a copy we support
  extract  game files out of an ISO (folders are used in place)
  decrypt  EBOOT.BIN -> EBOOT.elf (the removable decryption module, or an ELF the player made)
  lift     PPU + SPU code -> C/C++ with the same scripts the project uses (scripts/, ps3recomp/tools)
  compile  CMake + Ninja with the chosen toolchain
  install  the exe, the decrypted ELF and a launcher into the install folder

Nothing here holds game code, data or keys. The game only ever comes from the player's copy.
"""
__version__ = "0.1.11"
