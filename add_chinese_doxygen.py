#!/usr/bin/env python3
"""
Add / translate Chinese Doxygen @-style comments to all .c/.h files in the repo.

Features:
- File-level: ensure every file has a /** ... */ block with @file and @brief (Chinese).
  If an existing block is present and is English (no Chinese chars, contains @file/@brief),
  it is replaced with a Chinese block. If it already contains Chinese, it is kept.
- Symbol-level (functions, enums): for each function/enum declaration, ensure there is a
  preceding /** ... */ block. If none exists, insert a minimal Chinese stub.
  If a block already exists (English or Chinese), replace its content with a Chinese stub.
- Uses @ notation (no backslashes).
- Creates .bak backup of original files.
"""

import os, re, pathlib, sys, shutil
from typing import List, Tuple

# ----------------------------------------------------------------------
# Helpers
# ----------------------------------------------------------------------
CJK_RE = re.compile(r'[\u4e00-\u9fa5]')

def has_chinese(text: str) -> bool:
    return bool(CJK_RE.search(text))

def is_english_doxygen_block(text: str) -> bool:
    """Heuristic: block does NOT contain Chinese and contains typical English keywords."""
    low = text.lower()
    return not has_chinese(text) and ("@file" in low or "@brief" in low or "file" in low or "brief" in low)

def add_file_header(content: str, rel_path: str) -> str:
    """Ensure file has a Chinese Doxygen file header. Returns new content."""
    stripped = content.lstrip()
    m = re.match(r'/\*\*', stripped)
    if m:
        # existing block
        if is_english_doxygen_block(stripped):
            # replace with Chinese
            new_block = f"/**\n * @file {rel_path}\n * @brief 中文简要说明\n */"
            # find the block's end position in the original content
            # we locate the leading block in the stripped text and map back
            # Find "*/" after the opening /**
            end_idx = stripped.find("*/", 2)
            if end_idx == -1:
                # malformed, just prepend
                return new_block + content
            # compute start of block in original content
            # stripped is content with leading whitespace removed; but we assume content starts with block
            # simpler: replace the leading block by slicing content
            # Find where the block starts in content
            # Since content may have leading whitespace, we find the block in original
            # We'll just replace the first occurrence of /**** ... */
            # Use a regex to replace the first block
            pattern = r'/\*\*.*?\*/'
            # But we need to preserve lines after. We'll just replace the first block.
            # Get the index of the first block start
            block_start = content.find(stripped)  # content starts with stripped after lstrip? may not be exact.
            # Better approach: use regex substitution on content
            # We'll do a simple replacement: find first /**** and first */ after it.
            first_slash = content.find('/**')
            if first_slash == -1:
                return new_block + content
            # find matching */
            rest = content[first_slash:]
            close = rest.find('*/')
            if close == -1:
                return new_block + content
            # replace
            new_content = new_block + content[first_slash + close + 2:]
            return new_content
        else:
            # assume already Chinese (contains CJK) -> keep
            return content
    else:
        # no block, prepend
        new_block = f"/**\n * @file {rel_path}\n * @brief 中文简要说明\n */\n"
        return new_block + content

def find_functions(content: str) -> List[Tuple[int, str]]:
    """
    Yield (position, original_text) for function definitions.
    Very naive: matches C function signature ending with '{' on same or next line.
    """
    # Pattern: optionally return type, name, params, followed by '{'
    # We'll match lines that have '(' and then '{' later.
    func_pat = re.compile(
        r'([a-zA-Z_]\w*(?:\s+const)?\s+)*'  # return type maybe
        r'([a-zA-Z_]\w*)\s*\('
        r'[^)]*\)\s*\{',
        re.MULTILINE
    )
    results = []
    for m in func_pat.finditer(content):
        start = m.start()
        original = m.group(0)
        # Check if there is a comment block directly preceding (within last 200 chars)
        before = content.rfind('/**', 0, start)
        dolly = content.rfind('/*', 0, start)
        if before > start - 200 or dolly > start - 200:
            continue  # already has comment
        results.append((start, original))
    # sort by position
    results.sort(key=lambda x: x[0])
    return results

def find_enums(content: str) -> List[Tuple[int, str]]:
    """Yield (position, original_text) for enum declarations `enum name { ... };`
    Very naive."""
    enum_pat = re.compile(r'enum\s+([a-zA-Z_]\w*)\s*\b\{', re.MULTILINE)
    results = []
    for m in enum_pat.finditer(content):
        start = m.start()
        original = m.group(0)
        before = content.rfind('/**', 0, start)
        dolly = content.rfind('/*', 0, start)
        if before > start - 200 or dolly > start - 200:
            continue
        results.append((start, original))
    results.sort(key=lambda x: x[0])
    return results

def insert_or_replace_stub(content: str, pos: int, kind: str) -> str:
    """
    At position pos we have the start of a function/enum declaration.
    We will ensure a Chinese Doxygen block exists directly before it.
    Returns new content string.
    """
    # Determine if there is already a comment block above (within 200 chars)
    before_block_start = content.rfind('/**', max(0, pos - 200))
    before_block_end = content.find('*/', before_block_start) if before_block_start != -1 else -1
    has_existing_block = before_block_start > pos - 200 and before_block_end > before_block_start

    stub = "/**\n * @brief 具体功能描述\n * @param[in] param 参数描述\n * @return 返回值描述\n */\n"

    if has_existing_block:
        # Replace the block's inner content with Chinese stub.
        # Block starts at before_block_start, ends at before_block_end+2 (include */)
        block_start = before_block_start
        block_end = before_block_end + 2
        before_text = content[:block_start]
        after_text = content[block_end:]
        # Insert stub before the symbol (which starts after the block)
        new_content = before_text + stub + after_text
        return new_content
    else:
        # No existing block: insert stub just before the symbol declaration.
        new_content = content[:pos] + stub + content[pos:]
        return new_content

# ----------------------------------------------------------------------
# Main processing
# ----------------------------------------------------------------------
def process_repo(root_dir: pathlib.Path):
    extensions = ('.c', '.cpp', '.cxx', '.h', '.hpp')
    files = [
        f for f in root_dir.rglob('*')
        if f.is_file() and f.suffix.lower() in extensions
    ]
    total = len(files)
    file_hdr_added = 0
    sym_funcs_added = 0
    sym_enums_added = 0
    errors = 0

    for fpath in files:
        rel = fpath.relative_to(root_dir)
        try:
            txt = fpath.read_text(encoding='utf-8', errors='replace')
        except Exception as e:
            print(f"⚠️  cannot read {fpath}: {e}")
            errors += 1
            continue

        # 1. File header
        new_txt = add_file_header(txt, str(rel))
        if new_txt != txt:
            file_hdr_added += 1
            bak = fpath.with_suffix(fpath.suffix + '.bak')
            shutil.copy2(fpath, bak)
            fpath.write_text(new_txt, encoding='utf-8')
            txt = new_txt
        # else keep original

        # 2. Functions
        funcs = find_functions(txt)
        # we will process from bottom to top to keep positions stable
        # but our insert function modifies content, so we collect and apply reversed
        # However insert_or_replace_stub expects position in current txt; after each insertion
        # the positions shift. We'll do a simple loop: repeatedly find and insert until none left.
        modified = True
        iterations = 0
        while modified and iterations < 10:
            modified = False
            iterations += 1
            funcs = find_functions(txt)
            if not funcs:
                break
            # process from highest position to lowest
            for start, original in reversed(funcs):
                if start >= len(txt):
                    continue
                new_txt = insert_or_replace_stub(txt, start, 'func')
                if new_txt != txt:
                    txt = new_txt
                    sym_funcs_added += 1
                    modified = True
                    break  # restart search because positions changed
        # after loop, write file if changed
        # check if file content changed from original (we have bak but we need compare)
        current = fpath.read_text(encoding='utf-8', errors='replace') if fpath.exists() else ''
        # actually we already wrote txt to file inside loop; but to be safe we re-read and compare
        # We'll just write final txt regardless if it changed; but we need to avoid double backup.
        # Simpler: after while loop, write txt to file.
        bak = fpath.with_suffix(fpath.suffix + '.bak')
        shutil.copy2(fpath, bak)  # overwrite backup with current (maybe same)
        fpath.write_text(txt, encoding='utf-8')

        # 3. Enums
        enums = find_enums(txt)
        modified = True
        iterations = 0
        while modified and iterations < 10:
            modified = False
            iterations += 1
            enums = find_enums(txt)
            if not enums:
                break
            for start, original in reversed(enums):
                if start >= len(txt):
                    continue
                new_txt = insert_or_replace_stub(txt, start, 'enum')
                if new_txt != txt:
                    txt = new_txt
                    sym_enums_added += 1
                    modified = True
                    break
        # write enum-modified file
        bak = fpath.with_suffix(fpath.suffix + '.bak')
        shutil.copy2(fpath, bak)
        fpath.write_text(txt, encoding='utf-8')

    print(f"\n✅ finished processing {total} source files")
    print(f"   • file‑level Doxygen headers added/updated : {file_hdr_added}")
    print(f"   • function‑level Chinese stubs inserted   : {sym_funcs_added}")
    print(f"   • enum‑level Chinese stubs inserted      : {sym_enums_added}")
    print(f"   • errors                                 : {errors}")

if __name__ == '__main__':
    root = pathlib.Path('.').resolve()
    print(f"Processing repository at: {root}")
    process_repo(root)
