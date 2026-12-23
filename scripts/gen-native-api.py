#!/usr/bin/env python3
"""Compile the existing NT registration declarations with PE32 node pointers."""
import argparse
import pathlib
import re

parser = argparse.ArgumentParser()
parser.add_argument('--root', type=pathlib.Path, required=True)
parser.add_argument('--out', type=pathlib.Path, required=True)
args = parser.parse_args()
lines = ['#include "backend/runtime/api/api.h"', '#include "sigdb_exports.h"']
for stem in ('thread', 'registry', 'volume', 'system', 'device', 'memory_hook', 'time', 'process'):
    source = (args.root / 'src/backend/runtime/handler' / (stem + '.c')).read_text(encoding='utf-8')
    for table, section, macro in [('ntdll_exports', 'ucapn$m', 'API_EXPORT'), ('ntdll_syscalls', 'ucsyn$m', 'API_SYSCALL')]:
        body = re.search(r'static api_export_define_t ' + table + r'\[[^]]*\]\s*=\s*\{(.*?)\};', source, re.S).group(1)
        entries = [(name, hook) for name, hook in re.findall(macro + r'\((\w+),\s*(\w+)\)', body) if name.startswith("Nt")]
        for name, hook in entries:
            lines.append('extern void winuc_amd64_' + hook + '(void);')
        name = 'api_native_' + stem + '_' + table
        lines.append('api_export_define_t ' + name + '[] = {')
        for export, hook in entries:
            lines.append('    {"' + export + '", API_HOOK_ADDRESS(&winuc_amd64_' + hook + '), &sigdb_x64_signature_' + export + ', NULL},')
        lines += ['};', '__declspec(allocate("' + section + '")) __attribute__((used))', 'static const api_export_module_t *const ' + name + '_registration =', '    &(const api_export_module_t){L"ntdll.dll", ' + name + ', sizeof(' + name + ')/sizeof(' + name + '[0])};']
args.out.parent.mkdir(parents=True, exist_ok=True)
args.out.write_text('\n'.join(lines) + '\n', encoding='utf-8')
