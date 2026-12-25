#!/usr/bin/env python3
"""Checks that the searches of flat_map which must not jump on a key comparison are compiled without such a jump.

Usage: check_search_codegen.py [compiler...]
Each compiler is a command: g++, clang++, cl, clang-cl. The default is c++, or cl on Windows; cl needs a Visual Studio command prompt.

Compiles tests/codegen/flat_map_search.cpp to assembly, at -O2 and -O3 where the compiler has both, and follows the jumps of every search loop.
A conditional jump that leaves the loop is the test of its end. One that stays in the loop whether taken or not depends on the keys:
allowed when it tests two values for equality, as between the members of a struct, and reported otherwise.

Exit code: 0 - no such jump but the known ones, 1 - another jump was found, 2 - a compiler failed or its assembly could not be read.
Why it matters: "The selection step" in container/performance.md.
"""

import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCE = ROOT / 'tests' / 'codegen' / 'flat_map_search.cpp'
CONTROL = 'control_with_jump'
# Reported, but no failure. For each, "Open leads" for flat_map in container/performance.md has the reason
KNOWN_JUMPS_OF_GCC_ON_ARM64 = {('-O3', 'search_pair')}

FUNCTION_START = re.compile(rf'_?(search_\w+|{CONTROL})(?::|\s+PROC\b)')
FUNCTION_END = re.compile(r'\.cfi_endproc|\.seh_endproc|\.size\s|\S+\s+ENDP')
LABEL = re.compile(r'([.$\w@?]+):')
# "#" followed by a digit is an immediate value on ARM64
COMMENT = re.compile(r'\s*(//|;|##|#(?![-\w])).*')

ARM_CONDITIONS = 'eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le'
CONDITIONAL_JUMP = re.compile(rf'j(?!mp$)[a-z]+$|b\.?({ARM_CONDITIONS})$|cbn?z$|tbn?z$')
EQUALITY_JUMP = re.compile(r'jn?[ez]$|b\.?(eq|ne)$')
JUMP = re.compile(r'(jmp|b)$')
RETURN = re.compile(r'(rep )?(ret|ud2|int3|brk|udf)\b')
# On ARM64 the shift may be part of another instruction: sub x0, x0, x0, lsr 1
HALVING = re.compile(r'(shr[a-z]?|lsr) (\w+|\w+, #?1|\w+, \w+, #?1)$|.*, lsr #?1$')
COMPARISON = re.compile(r'(v?u?comis[sd]|fcmpe?|cmp|ccmp) ')
# x86 arithmetic has one or two operands. The same names with one more are ARM64 instructions that leave the flags alone
SETS_FLAGS = re.compile(COMPARISON.pattern + r'|(cmn|test|tst|adds|subs|ands|bics|negs|adcs|sbcs) '
                        r'|(add|sub|and|or|xor|adc|sbb|shl|shr|sar) [^,]+(,[^,]+)?$|(neg|inc|dec) [^,]+$')
CONSTANT_OPERAND = re.compile(r', #?-?\d[\w.]*$')


class UnreadableAssembly(Exception):
    pass


def is_microsoft_style(compiler):
    return pathlib.Path(compiler).stem.lower() in ('cl', 'clang-cl')


def target_machine(compiler):
    return subprocess.run([compiler, '-dumpmachine'], capture_output=True, text=True, check=True).stdout


def compile_to_assembly(compiler, optimization, directory):
    output = pathlib.Path(directory) / 'search.asm'
    if is_microsoft_style(compiler):
        options = ['/nologo', '/std:c++20', '/permissive-', '/Zc:__cplusplus', '/EHsc', '/DNDEBUG', optimization, f'/I{ROOT}', '/c',
                   '/FA', f'/Fa{output}', f'/Fo{output.with_suffix(".obj")}']
    else:
        intel_syntax = ['-masm=intel'] if re.match(r'x86_64|i\d86|amd64', target_machine(compiler)) else []
        options = ['-std=c++20', '-DNDEBUG', optimization, f'-I{ROOT}', '-S', *intel_syntax, '-o', str(output)]
    result = subprocess.run([compiler, *options, str(SOURCE)], stdout=subprocess.PIPE, text=True, errors='replace')
    if result.returncode != 0:
        print(result.stdout, end='') # The errors of cl. The other compilers have already written theirs to stderr
        result.check_returncode()
    return output.read_text(errors='replace')


def is_gcc_for_arm64(compiler):
    if is_microsoft_style(compiler) or not target_machine(compiler).startswith('aarch64'):
        return False
    # g++ can be a name of Clang, as on macOS
    return 'clang' not in subprocess.run([compiler, '--version'], capture_output=True, text=True, check=True).stdout.lower()


def functions(assembly):
    """The labels and instructions of every function to check, by its name"""
    result, name = {}, None
    for line in assembly.splitlines():
        line = re.sub(r'\s+', ' ', COMMENT.sub('', line)).strip()
        if start := FUNCTION_START.match(line):
            name = start.group(1)
            result[name] = []
        elif FUNCTION_END.match(line):
            name = None
        elif name and line and (LABEL.fullmatch(line) or not line.startswith('.')):
            result[name].append(line)
    return result


def search_loop(lines):
    """The instructions, the successors of each, and the indices of those in the loop that halves the number of keys"""
    instructions, labels = [], {}
    for line in lines:
        if label := LABEL.fullmatch(line):
            labels[label.group(1)] = len(instructions)
        else:
            instructions.append(line)

    successors = []
    for index, instruction in enumerate(instructions):
        operation = instruction.split()[0]
        target = labels.get(re.split(r'[ ,]+', instruction)[-1])
        following = [index + 1] if index + 1 < len(instructions) else []
        if CONDITIONAL_JUMP.match(operation):
            successors.append(following + ([target] if target is not None else []))
        elif JUMP.match(operation):
            successors.append([target] if target is not None else [])
        else:
            successors.append([] if RETURN.match(instruction) else following)

    def reachable(start):
        found, pending = set(), list(successors[start])
        while pending:
            index = pending.pop()
            if index < len(instructions) and index not in found:
                found.add(index)
                pending.extend(successors[index])
        return found

    reached = [reachable(index) for index in range(len(instructions))]
    loops = {frozenset(other for other in reached[index] if index in reached[other])
             for index, instruction in enumerate(instructions) if HALVING.match(instruction) and index in reached[index]}
    if len(loops) != 1:
        raise UnreadableAssembly(f'{len(loops)} search loops found instead of one')
    return instructions, successors, loops.pop()


def tests_values_for_equality(instructions, index):
    if not EQUALITY_JUMP.match(instructions[index].split()[0]):
        return False
    for instruction in reversed(instructions[:index]):
        if SETS_FLAGS.match(instruction):
            # A comparison with a constant may test the result of an earlier one: the keys are not known to the compiler
            return bool(COMPARISON.match(instruction)) and not CONSTANT_OPERAND.search(instruction)
    return False


def jumps_on_the_order(lines):
    instructions, successors, loop = search_loop(lines)
    jumps = [index for index in sorted(loop) if CONDITIONAL_JUMP.match(instructions[index].split()[0])]
    for index in jumps:
        if len(successors[index]) != 2:
            raise UnreadableAssembly(f'"{instructions[index]}" leads out of the function')
    return [instructions[index] for index in jumps if loop.issuperset(successors[index]) and not tests_values_for_equality(instructions, index)]


def check(compiler, optimization):
    """Prints the findings, returns the exit code"""
    title = f'{compiler} {optimization}'
    try:
        known = {name for level, name in KNOWN_JUMPS_OF_GCC_ON_ARM64 if level == optimization and is_gcc_for_arm64(compiler)}
        with tempfile.TemporaryDirectory() as directory:
            listings = functions(compile_to_assembly(compiler, optimization, directory))
        expected = set(re.findall(r'^SEARCH\((\w+),', SOURCE.read_text(), re.MULTILINE))
        if missing := {f'search_{name}' for name in expected} - listings.keys():
            raise UnreadableAssembly(f'functions not found: {", ".join(sorted(missing))}')
        if not jumps_on_the_order(listings.pop(CONTROL, [])):
            raise UnreadableAssembly(f'the jump in {CONTROL}() was not found')

        found = {}
        for name, lines in listings.items():
            try:
                found[name] = jumps_on_the_order(lines)
            except UnreadableAssembly as error:
                raise UnreadableAssembly(f'{name}(): {error}') from error
    except subprocess.CalledProcessError as error:
        print(f'{title}: ERROR: the compiler failed, exit code {error.returncode}')
        return 2
    except (OSError, UnreadableAssembly) as error:
        print(f'{title}: ERROR: {error}')
        return 2

    with_jumps = {name: jumps for name, jumps in found.items() if jumps}
    for name, jumps in with_jumps.items():
        print(f'{title}: {"known: " if name in known else ""}{name}() jumps on the order of two keys: {"; ".join(jumps)}')
    print(f'{title}: {len(found) - len(with_jumps)} of {len(found)} searches have no jump on the order of two keys')
    return 1 if with_jumps.keys() - known else 0


def main():
    compilers = sys.argv[1:] or ['cl' if sys.platform == 'win32' else 'c++']
    results = []
    for compiler in compilers:
        results += [check(compiler, optimization) for optimization in (['/O2'] if is_microsoft_style(compiler) else ['-O2', '-O3'])]
    return max(results)


if __name__ == '__main__':
    sys.exit(main())
