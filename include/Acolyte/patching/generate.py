"""Register functions marked with [[acolyte::patch]]."""

import hashlib
import json
import re
import sys
from pathlib import Path


# Keep the original offsets so errors point to the line in the mod
NON_CODE = re.compile(
    r'//(?:\\\n|[^\n])*|/\*.*?\*/|(?:u8|[LuU])?R"(?P<raw>[^\s()\\]{0,16})\(.*?\)(?P=raw)"'
    r'|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|^[ \t]*\#(?:\\\n|[^\n])*',
    re.S | re.M)
TAG = re.compile(r'\[\[\s*acolyte\s*::\s*(\w+)\s*\(([^()]*)\)\s*\]\]')
TAG_START = re.compile(r'\[\[\s*acolyte\s*::')
METHOD = re.compile(r'\s*(?:(?:static|inline|constexpr)\s+)*(void|bool)\s+(\w+)\s*\(([^()]*)\)\s*(?:noexcept\s*)?([;{])')
PRIORITIES = ('High', 'Normal', 'Low')


def mask(text):
    return NON_CODE.sub(lambda m: re.sub(r'[^\n]', ' ', m[0]), text)


def signatures():
    header = mask((Path(__file__).resolve().parent.parent / 'patches.h').read_text(encoding='utf-8'))
    fields = {}
    for match in re.finditer(r'struct (\w+)(?: : (\w+))?\s*\{([^{}]*)\};', header):
        name, parent, body = match.groups()
        members = fields.get(parent, {}).copy()
        for decl in body.split(';'):
            member = re.fullmatch(r'\s*(.+?)\s+(\w+)\s*', decl.strip())
            if member:
                field_type, field_name = member.groups()
                members[field_name] = field_type
        fields[name] = members
    targets = {}
    for ns in re.finditer(r'namespace (\w+)\s*\{([^{}]*)\}', header):
        for target in re.finditer(r'detail::Target<(\w+), (\w+),[^>]+> (\w+);', ns[2]):
            targets[ns[1] + '::' + target[3]] = {'Prefix': target[1], 'Postfix': target[2]}
    return fields, targets


def generate(path, relative, text=None):
    if text is None:
        text = path.read_text(encoding='utf-8-sig')
    code = mask(text)
    filename = json.dumps(path.as_posix())
    if not TAG_START.search(code):
        return f'#line 1 {filename}\n' + text
    fields, targets = signatures()
    edits = []
    used_tags = set()
    braces = {}
    stack = []
    for token in re.finditer('[{}]', code):
        if token[0] == '{':
            stack.append(token.start())
        elif stack:
            braces[stack.pop()] = token.end()

    def fail(pos, msg):
        raise ValueError(f'{path}({text.count(chr(10), 0, pos) + 1}): error: {msg}')

    def consume(tag):
        used_tags.add(tag.start())
        edits.append((tag.start(), tag.end(), re.sub(r'[^\n]', ' ', tag[0])))

    def add(method, target, phase, priority, member):
        pos = method.start()
        if phase not in ('Prefix', 'Postfix') or priority not in PRIORITIES:
            fail(pos, 'expected Prefix or Postfix and an optional High, Normal or Low priority')
        result, name, params, terminator = method.groups()
        if member and not re.search(r'\bstatic\b', method[0].split('(')[0]):
            fail(pos, f'{name} must be static')
        context = targets[target][phase]
        if result != 'void':
            hint = '; use decision to allow or deny the action' if 'decision' in fields[context] and phase == 'Prefix' else ''
            fail(pos, f'{target}.{phase} returns void{hint}')
        available = fields[context]
        args, checks = [], []
        seen = set()
        parameters = [] if params.strip() in ('', 'void') else params.split(',')
        for param in parameters:
            decl = re.fullmatch(r'(.+?)([a-zA-Z_]\w*)\s*', param.strip())
            if not decl or decl[2] not in available or decl[2] in seen:
                fail(pos, f'{target}.{phase}: invalid parameter "{param.strip()}". Available: ' +
                     ', '.join(f'{t} {n}' for n, t in available.items()))
            typ, field = decl.groups()
            seen.add(field)
            if available[field] == 'PatchDecision&' and '&' not in typ:
                fail(pos, f'{target}.{phase}: take decision as sdk::PatchDecision&')
            if '&' in typ and not re.search(r'\bconst\b', typ) and '&' not in available[field]:
                fail(pos, f'{target}.{phase}: {field} is read only')
            arg = 'event.' + field
            checks.append(f'static_assert(std::is_same_v<std::remove_cvref_t<{typ}>, '
                          f'std::remove_cvref_t<decltype({arg})>>, "{target}.{phase}: expected {available[field]} {field}");')
            args.append(arg)
        end = method.end() if terminator == ';' else braces.get(method.end() - 1)
        if end is None:
            fail(pos, f'cannot find end of {name}')
        storage = 'inline static' if member else 'static'
        line = text.count('\n', 0, end) + 1
        call = f'{name}({", ".join(args)})'
        adapter = (f'\n{storage} ::sdk::detail::TaggedPatch acolytePatch{pos}{{{json.dumps(relative)}, {pos}, +[]() {{\n'
                   f'    ::sdk::{target}.{phase}(+[](::sdk::{context}& event) {{\n'
                   + ''.join('        ' + check + '\n' for check in checks)
                   + f'        {call};\n    }}, ::sdk::Priority::{priority});\n}}}};\n#line {line} {filename}\n')
        edits.append((end, end, adapter))

    tags = list(TAG.finditer(code))
    for rpc in re.finditer(r'\[\[\s*acolyte\s*::\s*rpc\s*\]\]', code):
        method = METHOD.match(code, rpc.end())
        if not method or method[1] != 'void':
            fail(rpc.start(), 'put rpc before a void function')
        if path.suffix.lower() in ('.h', '.hpp', '.hh', '.inl') and re.search(r'\bstatic\b', method[0].split('(')[0]):
            fail(rpc.start(), 'use an inline RPC function with external linkage in a shared header')
        consume(rpc)
        name = method[2]
        pos = method.end() if method[4] == ';' else braces.get(method.end() - 1)
        if pos is None: fail(rpc.start(), 'cannot find end of RPC')
        ident = hashlib.sha256(f'{relative}:{rpc.start()}'.encode()).hexdigest()[:16]
        line = text.count('\n', 0, pos) + 1
        # Keep the wire name independent of the declaration's line number
        key = json.dumps(relative + '/' + name)
        edits.append((pos, pos, f'\ninline ::sdk::detail::TaggedPatch acolyteRpc{ident}{{{json.dumps(relative)}, {rpc.start()}, +[]() {{'
            f' if (!::sdk::Net::detail::Register<&{name}>({key}, &{name}))'
            f' throw std::runtime_error("Conflicting RPC registration: " {key}); }} }};\n#line {line} {filename}\n'))
    for tag in tags:
        if tag[1] != 'extra':
            continue
        if not re.search(r'\bstruct\s*$', code[:tag.start()]):
            fail(tag.start(), 'put extra after the struct keyword')
        args = text[tag.start(2):tag.end(2)]
        storage = re.fullmatch(r'\s*("[A-Za-z0-9_.:/-]{1,255}")\s*(?:,\s*(Save)\s*)?', args)
        body = re.match(r'\s*(\w+)\s*(?:final\s*)?\{', code[tag.end():])
        if not storage or not body:
            fail(tag.start(), 'expected struct [[acolyte::extra("mod.name", Save)]] Name { ... };')
        name = body[1]
        start = tag.end() + body.end()
        end = braces.get(start - 1)
        if end is None:
            fail(start, 'cannot find end of extra data struct')
        consume(tag)
        members = []
        cursor = start
        while cursor < end - 1:
            semi = code.find(';', cursor, end - 1)
            if semi == -1:
                if code[cursor:end-1].strip():
                    fail(cursor, 'expected a field declaration')
                break
            decl = code[cursor:semi].strip()
            if not decl:
                cursor = semi + 1
                continue
            field = re.fullmatch(r'([\w:<> ,]+?)\s+(\w+)\s*(?:=.*|\{.*\})?', decl, re.S)
            if not field or re.search(r'\b(static|const|using|friend|volatile|mutable|typedef)\b', field[1]):
                fail(cursor, 'expected a writable data member; use a custom codec for this declaration')
            depth = 0
            for c in field[1]:
                if c == '<': depth += 1
                if c == '>': depth -= 1
                if c == ',' and depth == 0: fail(cursor, 'declare one field per line')
            members.append(field[2])
            cursor = semi + 1
        line = text.count('\n', 0, end) + 1
        visit = ''.join(f'    visit("{m}", value.{m});\n' for m in members)
        edits.append((end - 1, end - 1,
            f'\n    template<class Visitor> friend void AcolyteFields({name}& value, Visitor&& visit) {{\n{visit}    }}'
            f'\n    template<class Visitor> friend void AcolyteFields(const {name}& value, Visitor&& visit) {{\n{visit}    }}\n'))
        semi = re.match(r'\s*;', code[end:])
        if not semi: fail(end, 'expected a semicolon after the extra data struct')
        pos = end + semi.end()
        ident = hashlib.sha256(f'{relative}:{tag.start()}'.encode()).hexdigest()[:16]
        save = 'true' if storage[2] else 'false'
        edits.append((pos, pos, f'\ninline ::sdk::detail::TaggedPatch acolyteExtra{ident}{{{json.dumps(relative)}, {tag.start()}, +[]() {{'
                      f' if (!::sdk::ExtraData::detail::RegisterFields<{name}>({storage[1]}, {save}))'
                      f' throw std::runtime_error("Conflicting extra data registration: " {storage[1]}); }} }};\n#line {line} {filename}\n'))
    for index, tag in enumerate(tags):
        if tag.start() in used_tags or tag[1] != 'patch':
            continue
        parts = [re.sub(r'\s+', '', part) for part in tag[2].split(',')]
        target = re.sub(r'^(?:::)?sdk::', '', parts[0])
        if target not in targets:
            fail(tag.start(), 'unknown patch target. Available: ' + ', '.join(targets))
        consume(tag)
        if len(parts) == 1:
            if not re.search(r'\b(struct|class)\s*$', code[:tag.start()]):
                fail(tag.start(), 'tag a struct after the struct keyword, or specify a phase for a free function')
            body = re.match(r'\s*\w+\s*(?:final\s*)?\{', code[tag.end():])
            if not body:
                fail(tag.start(), 'expected a patch struct definition')
            start = tag.end() + body.end()
            stop = braces.get(start - 1)
            if stop is None:
                fail(start, 'cannot find end of patch struct')
            # A function declared inside a method isn't a patch on the struct
            cursor, count = start, 0
            while cursor < stop - 1:
                priority = 'Normal'
                priority_tag = TAG.match(code, cursor)
                if priority_tag and priority_tag[1] == 'priority':
                    priority = priority_tag[2].strip()
                    method = METHOD.match(code, priority_tag.end())
                    if not method or method[2] not in ('Prefix', 'Postfix'):
                        fail(cursor, 'put priority directly before a Prefix or Postfix')
                    consume(priority_tag)
                else:
                    method = METHOD.match(code, cursor)
                if method:
                    if method[2] in ('Prefix', 'Postfix'):
                        add(method, target, method[2], priority, True)
                        count += 1
                    cursor = braces[method.end() - 1] if method[4] == '{' else method.end()
                elif code[cursor] == '{' and cursor in braces:
                    cursor = braces[cursor]
                else:
                    cursor += 1
            if not count:
                fail(start, 'patch struct has no Prefix or Postfix')
        else:
            method_at = tag.end()
            priority = parts[2] if len(parts) == 3 else 'Normal'
            has_priority = len(parts) == 3
            for nearby in tags[max(0, index - 1):index + 2]:
                if nearby[1] != 'priority':
                    continue
                before = nearby.end() <= tag.start() and not code[nearby.end():tag.start()].strip()
                after = nearby.start() >= tag.end() and not code[tag.end():nearby.start()].strip()
                if before or after:
                    if nearby.start() in used_tags or has_priority:
                        fail(nearby.start(), 'priority was already specified for this patch')
                    has_priority = True
                    priority = nearby[2].strip()
                    consume(nearby)
                    method_at = max(method_at, nearby.end())
            method = METHOD.match(code, method_at)
            if not method or len(parts) not in (2, 3):
                fail(tag.start(), 'expected a tagged void function')
            add(method, target, parts[1], priority, False)
    for tag in TAG_START.finditer(code):
        if tag.start() not in used_tags:
            fail(tag.start(), 'invalid or misplaced Acolyte annotation')
    for start, end, edit in sorted(edits, reverse=True):
        text = text[:start] + edit + text[end:]
    return f'#include <Acolyte/patching/module.h>\n#include <Acolyte/net.h>\n#line 1 {filename}\n' + text


# Rewrite project includes that lead to a tagged header. Each translation unit keeps its own
# generated files, the inline registration in a shared header still has one address in the DLL
INCLUDE = re.compile(r'^([ \t]*#[ \t]*include[ \t]*)([<"])([^>"\n]+)[>"]', re.M)


def translation_unit(source, relative, output, root, include_dirs):
    files, includes, tagged = {}, {}, set()
    roots = [root, *include_dirs]
    sdk = Path(__file__).resolve().parent.parent.parent
    def scan(path):
        if path in files:
            return
        text = path.read_text(encoding='utf-8-sig')
        files[path] = text
        includes[path] = []
        if TAG_START.search(mask(text)):
            tagged.add(path)
        for match in INCLUDE.finditer(text):
            search = [path.parent, *roots] if match[2] == '"' else roots
            for directory in search:
                target = (directory / match[3]).resolve()
                if target.is_file():
                    includes[path].append((match, target))
                    if (target.suffix.lower() in ('.h', '.hpp', '.hh', '.inl') and
                            any(r in target.parents for r in roots) and sdk not in target.parents):
                        scan(target)
                    break
    scan(source)
    affected = set(tagged)
    while True:
        previous = len(affected)
        affected.update(p for p, entries in includes.items() if any(t in affected for _, t in entries))
        if len(affected) == previous:
            break
    shadow = {p: output.with_suffix('.headers') / (hashlib.sha256(p.as_posix().encode()).hexdigest()[:16] + '.h')
              for p in affected if p != source}
    for p in [*shadow, source]:
        dest = shadow.get(p, output)
        dest.parent.mkdir(parents=True, exist_ok=True)
        if p == source and p not in affected:
            contents = '#include ' + json.dumps(p.as_posix()) + '\n'
        else:
            rel = relative if p == source else next(p.relative_to(r).as_posix() for r in roots if r in p.parents)
            contents = generate(p, rel, files[p])
            targets = {m[0]: m[1] + json.dumps(shadow.get(t, t).as_posix()) for m, t in includes[p]}
            contents = INCLUDE.sub(lambda m: targets.get(m[0], m[0]), contents)
        dest.write_text(contents, encoding='utf-8')
    def dep(path):
        return path.as_posix().replace(' ', '\\ ').replace('#', '\\#').replace('$', '$$')
    output.with_suffix('.d').write_text(dep(output) + ': ' + ' '.join(dep(p) for p in files), encoding='utf-8')


if __name__ == '__main__':
    source, relative, output, *dirs = sys.argv[1:]
    try:
        path = Path(source).resolve()
        if dirs:
            translation_unit(path, relative, Path(output).resolve(), Path(dirs[0]).resolve(),
                             [Path(d).resolve() for d in dirs[1:] if d])
        else:
            dest = Path(output)
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_text(generate(path, relative), encoding='utf-8')
    except (OSError, ValueError) as error:
        sys.exit(str(error))
