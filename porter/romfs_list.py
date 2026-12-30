# The RomFS list: every directory of the game's RomFS with its entries' names, types and sizes, as romfs.lst in every non-container data pack (unless the profile's android.tsv says romfs_list no). The installer
# puts it on the device, with the DM_ROMFS_LIST row in env.txt, only when the RomFS goes onto the SD card (--romfs-at sd, install.py). The host
# (dm/host/hle_fs.c romfs_list_load, DM_ROMFS_LIST) answers the game's directory listings and name lookups from it. Without it each listing is a readdir and a stat a file (a packed file is
# opened too, for its original size), which an SD card answers slowly: Rune Factory 5 waited 10 s to over 40 s at boot for one folder of 43,697 files.
# Text, one entry a line: "NXRL 1"; for each directory "D<tab>path from the root" ('/'-separated, empty for the root), then its "S<tab>name" (a directory) and "F<tab>size<tab>name" (a file);
# at the end "E<tab>number of directories", by which the host sees that the list is whole.
import os
from pathlib import Path


def lines(src):
    """The list of the RomFS folder src, line by line; ValueError when a name cannot be written in it"""
    src = str(src); yield 'NXRL 1'; todo, n = [''], 0
    while todo:
        rel = todo.pop(); n += 1; yield f'D\t{rel}'
        with os.scandir(os.path.join(src, rel)) as it: ents = sorted(it, key=lambda e: e.name.encode('utf-8'))
        for e in ents:
            if any(c in e.name for c in '\t\r\n'): raise ValueError(e.name)
            if e.is_dir(): yield f'S\t{e.name}'; todo.append(f'{rel}/{e.name}' if rel else e.name)
            else: yield f'F\t{e.stat().st_size}\t{e.name}'
    yield f'E\t{n}'


def write(src, out):
    """Write the list of the extracted RomFS src (not a packed copy: the sizes are the original files') to out. Returns whether it could be written"""
    try: text = '\n'.join(lines(src)) + '\n'
    except ValueError: return False   # (UnicodeEncodeError, a name that is no text, is one too)
    Path(out).write_text(text, encoding='utf-8', newline='\n'); return True
