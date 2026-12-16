#!/usr/bin/env python3

# Copyright © Canonical Ltd.
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License version 2 or 3
# as published by the Free Software Foundation.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <http://www.gnu.org/licenses/>.

import logging
import sys
import os
import argparse
import glob
import itertools
import re
import concurrent.futures
from pathlib import Path
from textwrap import dedent
from typing import Optional, TypedDict
from collections import OrderedDict
import bisect

logging.basicConfig(level=logging.INFO)
_logger = logging.getLogger(__name__)

LIBRARY_NOT_FOUND_ERROR_MSG: str = """\
    Please install libclang-dev and python3-clang, with matching LLVM versions.
    If libclang is installed in a non-standard location, point to it with (e.g.)
        export MIR_SYMBOLS_MAP_GENERATOR_CLANG_SO_PATH=/usr/lib/llvm-21/lib/libclang.so.1"""

try:
    import clang.cindex
except ModuleNotFoundError as e:
    _logger.error("Could not import clang in python.")
    _logger.exception(e)
    sys.exit(1)


def _llvm_major_version(path: str) -> int:
    match = re.search(r"(?:llvm-|libclang-|libclang\.so\.)(\d+)", path)
    return int(match.group(1)) if match else -1


def find_libclang() -> Optional[str]:
    """
    Returns the path of the libclang shared library to use, or None if none was found.

    Prefers the LLVM version the Python bindings were built for, then the newest one.
    """
    # The bindings default to the library name of their own version (e.g. "libclang-21.so")
    bindings_version = _llvm_major_version(clang.cindex.Config().get_filename() or "")

    patterns = [
        "/usr/lib/llvm-*/lib/libclang-*.so.1",  # Debian, Ubuntu
        "/usr/lib/llvm-*/lib/libclang.so.1",
        "/usr/lib/*-linux-gnu/libclang-*.so.1",
        "/usr/lib64/libclang.so.*",  # Fedora
        "/usr/lib/libclang.so.*",  # Alpine, Arch
    ]
    candidates = itertools.chain.from_iterable(map(glob.glob, patterns))
    return max(
        candidates,
        key=lambda path: (
            bindings_version != -1 and _llvm_major_version(path) == bindings_version,
            _llvm_major_version(path),
        ),
        default=None,
    )


HIDDEN_SYMBOLS = {
    "miral::ApplicationInfo::add_window*;",
    "miral::ApplicationInfo::remove_window*;",
    "miral::SessionLockListener::?SessionLockListener*;",
    "miral::WaylandExtensions::Context::?Context*;",
    "miral::WaylandExtensions::Context::Context*;",
    "miral::WaylandExtensions::EnableInfo::EnableInfo*;",
    "miral::WindowInfo::add_child*;",
    "miral::WindowInfo::remove_child*;",
    "vtable?for?miral::WaylandExtensions::Context;",
    "mir::DefaultServerConfiguration::pointer_input_dispatcher*;",
    "miral::CursorScale::CursorScale*;",
    "miral::Keymap::Keymap*;",
    "miral::InputConfiguration::InputConfiguration*;",
    "miral::OutputFilter::OutputFilter*;",
    "mir::input::Transformer::?Transformer*;",
    "non-virtual?thunk?to?mir::input::Transformer::?Transformer*;",
    "typeinfo?for?mir::input::Transformer;",
    "vtable?for?mir::input::Transformer;",
    "miral::MouseKeysConfig::MouseKeysConfig*;",
    "miral::MouseKeysConfig::disable*;",
    "miral::MouseKeysConfig::disabled*;",
    "miral::MouseKeysConfig::enable*;",
    "miral::MouseKeysConfig::enabled*;",
    "miral::SystemdIntegration::notify_started*;",
    "miral::TouchEmulator::disable*;",
    "miral::TouchEmulator::disabled*;",
    "miral::TouchEmulator::enable*;",
    "miral::TouchEmulator::enabled*;",
    "miral::TouchEmulator::operator*;",
    "miral::operator*;",
    # HACK: Need to properly handle symbol added in https://github.com/canonical/mir/pull/5334
    "miral::pre_init*;",
    "mir::DefaultServerConfiguration::the_broadcasting_session_event_sink*;",
    "mir::DefaultServerConfiguration::the_platform_libaries*;",
    "mir::GLibMainLoop::handle_exception*;",
    "mir::GLibMainLoop::should_process_actions_for*;",
    "mir::detail::SignalSources::dispatch_pending_signal*;",
    "mir::detail::SignalSources::dispatch_signal*;",
    "mir::detail::SignalSources::ensure_signal_is_handled*;",
    "mir::detail::SignalSources::read_pending_signal*;",
    "mir::frontend::SessionCredentials::resolve_if_flatpak*;",
    "mir::frontend::SessionCredentials::resolve_if_snap*;",
    "mir::input::CursorController::set_cursor_image_locked*;",
    "mir::input::CursorController::update_cursor_image_locked*;",
    "mir::input::CursorObserverMultiplexer::send_initial_state_locked*;",
    "mir::input::Validator::ensure_stream_validity_locked*;",
    "mir::input::Validator::handle_touch_event*;",
    "mir::input::VirtualInputDevice::apply_settings*;",
    "mir::input::VirtualInputDevice::get_device_info*;",
    "mir::input::VirtualInputDevice::get_pointer_settings*;",
    "mir::input::VirtualInputDevice::get_touchpad_settings*;",
    "mir::input::VirtualInputDevice::get_touchscreen_settings*;",
    "mir::input::VirtualInputDevice::start*;",
    "mir::input::VirtualInputDevice::stop*;",
    "mir::input::receiver::XKBMapperRegistrar::get_compose_state*;",
    "mir::input::receiver::XKBMapperRegistrar::get_keymapping_state*;",
    "mir::input::receiver::XKBMapperRegistrar::notify_leds_changed*;",
    "mir::input::receiver::XKBMapperRegistrar::set_keymap*;",
    "mir::input::receiver::XKBMapperRegistrar::update_modifier*;",
    "mir::scene::BasicSurface::clear_frame_posted_callbacks*;",
    "mir::scene::BasicSurface::content_top_left*;",
    "mir::scene::BasicSurface::linearised_track_outputs*;",
    "mir::scene::BasicSurface::set_preferred_orientation*;",
    "mir::scene::BasicSurface::track_outputs*;",
    "mir::scene::BasicSurface::update_frame_posted_callbacks*;",
    "mir::scene::OutputPropertiesCache::get_cache*;",
    "mir::shell::AbstractShell::add_grabbing_popup*;",
    "mir::shell::SystemCompositorWindowManager::add_session*;",
    "mir::shell::SystemCompositorWindowManager::add_surface*;",
    "mir::shell::SystemCompositorWindowManager::handle_keyboard_event*;",
    "mir::shell::SystemCompositorWindowManager::handle_pointer_event*;",
    "mir::shell::SystemCompositorWindowManager::handle_raise_surface*;",
    "mir::shell::SystemCompositorWindowManager::handle_request_move*;",
    "mir::shell::SystemCompositorWindowManager::handle_request_resize*;",
    "mir::shell::SystemCompositorWindowManager::handle_touch_event*;",
    "mir::shell::SystemCompositorWindowManager::modify_surface*;",
    "mir::shell::SystemCompositorWindowManager::remove_session*;",
    "mir::shell::SystemCompositorWindowManager::remove_surface*;",
    "mir::shell::SystemCompositorWindowManager::surface_ready*;",
}


class HeaderDirectory(TypedDict):
    path: str
    is_internal: bool


class LibraryInfo(TypedDict):
    header_directories: list[HeaderDirectory]
    map_file: str


def get_version_from_library_version_str(version: str) -> str:
    """
    Given a string like MIR_SERVER_INTERNAL_5.0.0, returns the version
    string (e.g. 5.0.0)
    """
    return version.split("_")[-1]


def get_major_version_from_str(version: str) -> int:
    """
    Given a string like 5.0.0, returns the major version (e.g. 5).
    """
    return int(version.split(".")[0])


class Symbol:
    name: str
    version: str
    is_c_symbol: bool

    def __init__(self, name: str, version: str, is_c_symbol: bool):
        self.name = name
        self.version = version
        self.is_c_symbol = is_c_symbol

    def is_internal(self) -> bool:
        return self.version.startswith("INTERNAL_")


def should_generate_as_class_or_struct(node: clang.cindex.Cursor):
    return (
        node.kind == clang.cindex.CursorKind.CLASS_DECL
        or node.kind == clang.cindex.CursorKind.STRUCT_DECL
    ) and node.is_definition()


def is_operator(node: clang.cindex.Cursor) -> bool:
    if node.spelling.startswith("operator"):
        remainder = node.spelling[len("operator") :]
        if any(not c.isalnum() for c in remainder):
            return True

    return False


def create_node_symbol_name(node: clang.cindex.Cursor) -> str:
    if is_operator(node):
        return "operator"
    elif node.kind == clang.cindex.CursorKind.DESTRUCTOR:
        return f"?{node.spelling[1:]}"
    else:
        return node.spelling


def has_vtable(node: clang.cindex.Cursor):
    # This method assumes that the node is a class/struct
    for child in node.get_children():
        if (
            child.kind == clang.cindex.CursorKind.CXX_METHOD
            or child.kind == clang.cindex.CursorKind.DESTRUCTOR
            or child.kind == clang.cindex.CursorKind.CONSTRUCTOR
            or child.kind == clang.cindex.CursorKind.CONVERSION_FUNCTION
        ) and child.is_virtual_method():
            return True

    # Otherwise, look up the tree
    base_classes: list[clang.cindex.Cursor] = []
    for child in node.semantic_parent.get_children():
        if child.kind != clang.cindex.CursorKind.CXX_BASE_SPECIFIER:
            continue

        class_or_struct_node = child.get_definition()
        if class_or_struct_node is None:
            continue

        base_classes.append(class_or_struct_node)

    for base in base_classes:
        if has_vtable(base):
            return True

    return False


def has_virtual_base_class(node: clang.cindex.Cursor):
    # This method assumes that the node is a class/struct

    result = False
    for child in node.get_children():
        if child.kind != clang.cindex.CursorKind.CXX_BASE_SPECIFIER:
            continue

        if clang.cindex.conf.lib.clang_isVirtualBase(child):
            result = True
        else:
            class_or_struct_node = child.get_definition()
            if class_or_struct_node is None:
                continue

            result = has_virtual_base_class(class_or_struct_node)

        if result:
            break

    return result


def is_inline_variable(node: clang.cindex.Cursor) -> bool:
    """
    Returns True if the variable is an inline definition.

    Static data members declared ``constexpr`` (and ``inline`` variables) are
    implicitly inline and are not emitted as exported symbols unless odr-used.
    Namespace-scope ``const``/``constexpr`` definitions have internal linkage.
    Declarations (``extern``, or ``static`` without an initializer) may still be
    defined in a .cpp file and exported, so they are not skipped.
    """
    return (
        node.kind == clang.cindex.CursorKind.VAR_DECL
        and node.is_definition()
        and node.storage_class != clang.cindex.StorageClass.EXTERN
        and (
            node.storage_class == clang.cindex.StorageClass.STATIC
            or node.type.is_const_qualified()
        )
    )


def is_function_inline(node: clang.cindex.Cursor):
    # This method assumes that the node is a FUNCTION_DECL.
    # Use libclang's dedicated query rather than node.is_definition(): the
    # latter is only a proxy for "inline" and, crucially, reports False once
    # PARSE_SKIP_FUNCTION_BODIES is in effect (the body it would key off is
    # skipped), which would wrongly emit symbols for inline free functions.
    # clang_Cursor_isFunctionInlined answers the question directly and is
    # stable regardless of whether function bodies were parsed.
    #
    # Also skip functions with internal linkage (static storage class): they
    # are never exported from the shared library regardless of whether they
    # are defined inline.  StorageClass is a declaration-level property and
    # is equally stable under PARSE_SKIP_FUNCTION_BODIES.
    if node.storage_class == clang.cindex.StorageClass.STATIC:
        return True
    return bool(clang.cindex.conf.lib.clang_Cursor_isFunctionInlined(node))


def _template_argument_spelling(node: clang.cindex.Cursor, index: int) -> str:
    """
    Returns the spelling of the template argument at ``index``.

    ``Type.get_template_argument_type()`` only works for type arguments. For a
    non-type argument (e.g. ``CLOCK_MONOTONIC``) it returns an invalid type with
    an empty spelling, which would render as ``<>`` and never match the real
    demangled name. Render integral arguments by value instead.
    """
    try:
        kind = node.get_template_argument_kind(index)
    except ValueError:
        # Newer libclang versions report argument kinds (template, pack, ...)
        # that the Python bindings do not know about. Fall back to the type.
        return node.type.get_template_argument_type(index).spelling

    if kind == clang.cindex.TemplateArgumentKind.INTEGRAL:
        return str(node.get_template_argument_value(index))
    return node.type.get_template_argument_type(index).spelling


def get_namespace_str(node: clang.cindex.Cursor) -> list[str]:
    if node.kind == clang.cindex.CursorKind.TRANSLATION_UNIT:
        return []

    spelling = node.spelling
    n_template_args = (
        node.type.get_num_template_arguments()
        if node.kind != clang.cindex.CursorKind.VAR_DECL
        else -1
    )
    if n_template_args != -1:
        template_types = [
            _template_argument_spelling(node, i) for i in range(n_template_args)
        ]
        spelling += "<" + ",".join(template_types) + ">"
    if is_operator(node):
        spelling = "operator"
    elif node.kind == clang.cindex.CursorKind.DESTRUCTOR:
        spelling = f"?{node.spelling[1:]}"

    return get_namespace_str(node.semantic_parent) + [spelling]


def traverse_ast(
    node: clang.cindex.Cursor, filename: str, result: set[str]
) -> set[str]:
    # Private functions still produce symbols in the shared library.
    is_function = node.kind in (
        clang.cindex.CursorKind.FUNCTION_DECL,
        clang.cindex.CursorKind.CXX_METHOD,
        clang.cindex.CursorKind.CONSTRUCTOR,
        clang.cindex.CursorKind.DESTRUCTOR,
        clang.cindex.CursorKind.CONVERSION_FUNCTION,
    )
    is_deleted = (
        node.kind != clang.cindex.CursorKind.FUNCTION_DECL
        and is_function
        and node.is_deleted_method()
    )
    if node.access_specifier == clang.cindex.AccessSpecifier.PRIVATE and (
        not is_function or is_deleted
    ):
        return result

    # Check if we need to output a symbol
    if (
        (node.location.file is not None and node.location.file.name == filename)
        and (
            (
                node.kind == clang.cindex.CursorKind.FUNCTION_DECL
                and not is_function_inline(node)
            )
            or node.kind == clang.cindex.CursorKind.CXX_METHOD
            or (
                node.kind == clang.cindex.CursorKind.VAR_DECL
                and not is_inline_variable(node)
            )
            or node.kind == clang.cindex.CursorKind.CONSTRUCTOR
            or node.kind == clang.cindex.CursorKind.DESTRUCTOR
            or node.kind == clang.cindex.CursorKind.CONVERSION_FUNCTION
            or should_generate_as_class_or_struct(node)
        )
        and not node.is_pure_virtual_method()
        and not node.is_anonymous()
    ):
        namespace_str = "::".join(get_namespace_str(node))
        _logger.debug(
            f"Emitting node {namespace_str} in file {node.location.file.name}"
        )

        def add_symbol_str(s: str):
            if "<" in s or ">" in s:
                s = s.replace("<", "?").replace(">", "?").replace(",", "*")
            s += ";"
            if s not in HIDDEN_SYMBOLS:
                result.add(s)

        # Classes and structs have a specific output
        if (
            node.kind == clang.cindex.CursorKind.CLASS_DECL
            or node.kind == clang.cindex.CursorKind.STRUCT_DECL
        ):
            if has_vtable(node):
                add_symbol_str(f"vtable?for?{namespace_str}")
            if has_virtual_base_class(node):
                add_symbol_str(f"VTT?for?{namespace_str}")
            add_symbol_str(f"typeinfo?for?{namespace_str}")
        else:

            def add_internal(s: str):
                add_symbol_str(f"{s}*")

            add_internal(namespace_str)

            # Check if we're marked virtual
            is_virtual = False
            if (
                node.kind == clang.cindex.CursorKind.CXX_METHOD
                or node.kind == clang.cindex.CursorKind.DESTRUCTOR
                or node.kind == clang.cindex.CursorKind.CONSTRUCTOR
                or node.kind == clang.cindex.CursorKind.CONVERSION_FUNCTION
            ) and node.is_virtual_method():
                add_internal(f"non-virtual?thunk?to?{namespace_str}")
                is_virtual = True
            else:
                # Check if we're marked override
                for child in node.get_children():
                    if child.kind == clang.cindex.CursorKind.CXX_OVERRIDE_ATTR:
                        add_internal(f"non-virtual?thunk?to?{namespace_str}")
                        is_virtual = True
                        break

            # If this is a virtual/override, then we iterate the virtual base
            # classes.. If we find find the provided method in those classes
            # we need to generate a a virtual?thunk?to? for the method/constructor/deconstructor.
            if is_virtual:

                def search_class_hierarchy_for_virtual_thunk(
                    derived: clang.cindex.Cursor,
                ):
                    assert (
                        derived.kind == clang.cindex.CursorKind.CLASS_DECL
                        or derived.kind == clang.cindex.CursorKind.STRUCT_DECL
                        or derived.kind == clang.cindex.CursorKind.CLASS_TEMPLATE
                        or derived.kind == clang.cindex.CursorKind.TYPEDEF_DECL
                    )

                    # Find the base classes for the derived class
                    base_classes: list[clang.cindex.Cursor] = []
                    for child in derived.get_children():
                        if child.kind != clang.cindex.CursorKind.CXX_BASE_SPECIFIER:
                            continue

                        class_or_struct_node = child.get_definition()
                        if class_or_struct_node is None:
                            continue

                        base_classes.append(class_or_struct_node)
                        if not clang.cindex.conf.lib.clang_isVirtualBase(child):
                            continue

                        # Search the immediate base classes for the function name
                        for other_child in class_or_struct_node.get_children():
                            if other_child.displayname == node.displayname:
                                add_internal(f"virtual?thunk?to?{namespace_str}")
                                return True

                    # Looks like it wasn't in any of our direct ancestors, so let's
                    # try their ancestors too
                    for base in base_classes:
                        if search_class_hierarchy_for_virtual_thunk(base):
                            return True

                    return False

                search_class_hierarchy_for_virtual_thunk(node.semantic_parent)
    elif node.location.file is not None:
        _logger.debug(
            f"NOT emitting node {node.spelling} in file {node.location.file.name}"
        )

    # Traverse down the tree if we can
    is_file = node.kind == clang.cindex.CursorKind.TRANSLATION_UNIT
    is_containing_node = (
        node.kind == clang.cindex.CursorKind.CLASS_DECL
        or node.kind == clang.cindex.CursorKind.STRUCT_DECL
        or node.kind == clang.cindex.CursorKind.NAMESPACE
    )
    if is_file or is_containing_node:
        if clang.cindex.conf.lib.clang_Location_isInSystemHeader(node.location):
            _logger.debug(f"Node is in a system header={node.location.file.name}")
            return result

        for child in node.get_children():
            traverse_ast(child, filename, result)
    else:
        _logger.debug(
            f"Nothing to process for node={node.spelling} in file={node.location.file.name}"
        )

    return result


def _parse_single_header(file_path: str, parse_args: list[str]) -> set[str]:
    """Parse a single header file and return the set of symbol strings it defines.

    Defined at module level (not as a closure) so it is picklable for use with
    concurrent.futures.ProcessPoolExecutor.  On Linux, ProcessPoolExecutor uses
    fork by default, so the clang.cindex.Config already set up in the parent
    process (SO path, library path) is inherited by each worker without any
    extra initialisation.
    """
    idx = clang.cindex.Index.create()
    parse_options = clang.cindex.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES
    tu = idx.parse(file_path, args=parse_args, options=parse_options)
    result: set[str] = set()
    traverse_ast(tu.cursor, file_path, result)
    return result


def process_directory(directory: Path, search_dirs: list[str]) -> set[str]:
    files = list(directory.rglob("*.h"))

    args = ["-std=c++26", "-x", "c++-header"]
    for dir in search_dirs:
        args.append(f"-I{dir}")

    # Parse all header files in parallel.  Each worker creates its own
    # clang.cindex.Index so libclang state is never shared across processes.
    combined: set[str] = set()
    with concurrent.futures.ProcessPoolExecutor() as executor:
        futures = [
            executor.submit(_parse_single_header, f.as_posix(), args) for f in files
        ]
        for future in concurrent.futures.as_completed(futures):
            combined |= future.result()

    return combined


def read_symbols_from_file(f: argparse.FileType, library_name: str) -> list[Symbol]:
    """
    Returns a list of symbols for each stanza in the symbols.map file.
    The returned list is ordered by version.
    """
    # WARNING: This is a very naive way to parse these files
    library_name = library_name.upper() + "_"
    retval: list[Symbol] = []
    version_str = None

    for line in f.readlines():
        if line.startswith(library_name):
            # This denotes that a new version
            version_str = line[len(library_name) :].split()[0]
        elif line.startswith("    "):
            line = line.strip()
            assert line.endswith(";")
            retval.append(Symbol(line, version_str, False))
        elif line.startswith("  "):
            line = line.strip()
            if (
                line.startswith("global:")
                or line.startswith("local:")
                or line == 'extern "C++" {'
                or line.startswith("}")
            ):
                continue

            # This is a c-symbol
            assert line.endswith(";")
            retval.append(Symbol(line, version_str, True))
    return retval


def get_added_symbols(
    previous_symbols: list[Symbol], new_symbols: Optional[set[str]], is_internal: bool
) -> list[str]:
    if new_symbols is None:
        return []
    added_symbols: set[str] = new_symbols.copy()
    for symbol in previous_symbols:
        if symbol.is_internal() == is_internal and symbol.name in added_symbols:
            added_symbols.remove(symbol.name)
    added_symbols = list(added_symbols)
    added_symbols.sort()
    return added_symbols


def report_symbols_diff(
    previous_symbols: list[Symbol], new_symbols: Optional[set[str]], is_internal: bool
) -> bool:
    """
    Prints the diff between the previous symbols and the new symbols.
    When new_symbols is None (no headers directory was provided), no diff is performed.
    Returns True if any symbols were added or deleted, False otherwise.
    """
    if new_symbols is None:
        print("")
        print("  \033[1mDiff skipped (no headers directory provided)\033[0m")
        return False

    added_symbols = get_added_symbols(previous_symbols, new_symbols, is_internal)

    if len(added_symbols) > 0:
        print("")
        print("  \033[1mNew Symbols 🟢🟢🟢\033[0m")
        for s in added_symbols:
            print(f"\033[92m    {s}\033[0m")

    # Deleted symbols — only consider wildcard C++ symbols (generated by this tool).
    # C symbols (is_c_symbol=True) and exact quoted C++ symbols (name starts with '"')
    # are manually maintained in the map and are not generated by the tool, so they
    # cannot be compared against new_symbols.
    deleted_symbols = set()
    for symbol in previous_symbols:
        if (
            is_internal == symbol.is_internal()
            and not symbol.is_c_symbol
            and not symbol.name.startswith('"')
            and symbol.name not in new_symbols
        ):
            deleted_symbols.add(symbol.name)
    deleted_symbols = list(deleted_symbols)
    deleted_symbols.sort()

    if len(deleted_symbols) > 0:
        print("")
        print("  \033[1mDeleted Symbols 🔻🔻🔻\033[0m")
        for s in deleted_symbols:
            print(f"\033[91m    {s}\033[0m")

    symbols_changed = len(deleted_symbols) > 0 or len(added_symbols) > 0

    if not symbols_changed:
        print("")
        print("  \033[1mNo symbol changes! ❤️\033[0m")

    return symbols_changed


def main():
    parser = argparse.ArgumentParser(
        description="This tool parses the header files of a provided in the Mir project "
        "and creates a list of new internal and external symbols.\n"
        "By default, the script updates the corresponding symbols.map file automatically. "
        "To view this diff only, the user may provide the --diff option.\n"
        + dedent(LIBRARY_NOT_FOUND_ERROR_MSG),
        formatter_class=argparse.RawTextHelpFormatter,
    )
    parser.add_argument(
        "--library-name",
        type=str,
        help="name of library",
        dest="library_name",
        required=True,
    )
    parser.add_argument(
        "--symbols-map-path",
        type=argparse.FileType("r+", encoding="latin-1"),
        help="absolute path to a symbols map",
        dest="symbols_map_path",
        required=True,
    )
    parser.add_argument(
        "--external-headers-directory",
        type=Path,
        help="absolute path to the directory containing the public-facing headers of this library",
        dest="external_headers",
    )
    parser.add_argument(
        "--internal-headers-directory",
        type=Path,
        help="absolute path to the directory containing private headers of this library",
        dest="internal_headers",
    )
    parser.add_argument(
        "--version", type=str, help="current version of the library", required=True
    )
    parser.add_argument(
        "--diff",
        action="store_true",
        help="if true a diff should be output to the console",
    )
    parser.add_argument(
        "--include-dirs",
        type=str,
        help="colon separated list of directories to search for symbols",
        required=True,
        dest="include_dirs",
    )

    args = parser.parse_args()

    if args.external_headers is None and args.internal_headers is None:
        parser.error(
            "at least one of --external-headers-directory or --internal-headers-directory is required"
        )
    for headers in (args.external_headers, args.internal_headers):
        if headers is not None and not headers.is_dir():
            parser.error(
                f"{headers} does not exist"
                if not headers.exists()
                else f"{headers} is not a directory"
            )

    if args.diff:
        _logger.info("symbols_map_generator is running in 'diff' mode")
    else:
        _logger.info("symbols_map_generator is running in 'output symbols' mode")

    # Point libclang to a file on the system
    if "MIR_SYMBOLS_MAP_GENERATOR_CLANG_SO_PATH" in os.environ:
        file_path = os.environ["MIR_SYMBOLS_MAP_GENERATOR_CLANG_SO_PATH"]
        _logger.info(f"MIR_SYMBOLS_MAP_GENERATOR_CLANG_SO_PATH is {file_path}")
        clang.cindex.Config.set_library_file(file_path)
    elif "MIR_SYMBOLS_MAP_GENERATOR_CLANG_LIBRARY_PATH" in os.environ:
        library_path = os.environ["MIR_SYMBOLS_MAP_GENERATOR_CLANG_LIBRARY_PATH"]
        _logger.info(f"MIR_SYMBOLS_MAP_GENERATOR_CLANG_LIBRARY_PATH is {library_path}")
        clang.cindex.Config.set_library_path(library_path)
    else:
        found_so = find_libclang()
        if found_so is None:
            _logger.error(
                "Could not find libclang. "
                "You may want to set MIR_SYMBOLS_MAP_GENERATOR_CLANG_SO_PATH "
                "if libclang is installed in a non-standard location."
            )
            exit(1)
        _logger.info("Using libclang at: %s", found_so)
        clang.cindex.Config.set_library_file(found_so)

    include_dirs = args.include_dirs.split(":")
    _logger.debug(f"Parsing with include directories: {include_dirs}")

    library = args.library_name
    version = args.version

    # Remove the patch version since we're not interested in it
    split_version = version.split(".")
    if len(split_version) == 3:
        version = f"{split_version[0]}.{split_version[1]}"

    _logger.info(
        f"Symbols map generation is beginning for library={library} with version={version}"
    )

    # Create a set that includes all of the available symbols.
    # None means "no headers directory was provided" — diff checks are skipped for that type.
    external_symbols: Optional[set[str]] = None
    if args.external_headers:
        _logger.info(f"Processing external headers directory: {args.external_headers}")
        external_symbols = process_directory(args.external_headers, include_dirs)

    internal_symbols: Optional[set[str]] = None
    if args.internal_headers:
        _logger.info(f"Processing internal headers directory: {args.internal_headers}")
        internal_symbols = process_directory(args.internal_headers, include_dirs)

    previous_symbols = read_symbols_from_file(args.symbols_map_path, library)

    if args.diff:
        print("External Symbols Diff:")
        has_changed_external_symbols = report_symbols_diff(
            previous_symbols, external_symbols, False
        )

        print("")
        print("Internal Symbols Diff:")
        has_changed_internal_symbols = report_symbols_diff(
            previous_symbols, internal_symbols, True
        )
        print("")
        if has_changed_external_symbols or has_changed_internal_symbols:
            exit(1)
    else:
        _logger.info(f"Outputting the symbols file to: {args.symbols_map_path.name}")

        # We now have a list of new external and internal symbols. Our goal now is to add them to the correct stanzas
        new_external_symbols = get_added_symbols(
            previous_symbols, external_symbols, False
        )
        new_internal_symbols = get_added_symbols(
            previous_symbols, internal_symbols, True
        )

        next_major = get_major_version_from_str(version)
        next_version = f"{library.upper()}_{version}"
        next_internal_version = f"{library.upper()}_INTERNAL_{version}"
        data_to_output: OrderedDict[str, dict[str, list[str]]] = OrderedDict()

        # Remake the stanzas for the previous symbols
        for symbol in previous_symbols:
            major = get_major_version_from_str(
                get_version_from_library_version_str(symbol.version)
            )

            # If we are going up by a major version, then we should add
            # all existing symbols to the new stanza
            if major == next_major:
                symbol_version = f"{library.upper()}_{symbol.version}"
            else:
                symbol_version = f"{library.upper()}_{version}"

            if symbol_version not in data_to_output:
                data_to_output[symbol_version] = {"c": [], "c++": []}
            if symbol.is_c_symbol:
                bisect.insort(data_to_output[symbol_version]["c"], symbol.name)
            else:
                bisect.insort(data_to_output[symbol_version]["c++"], symbol.name)

        # Add the external symbols
        for symbol in new_external_symbols:
            if next_version not in data_to_output:
                data_to_output[next_version] = {"c": [], "c++": []}
            bisect.insort(data_to_output[next_version]["c++"], symbol)

        # Add the internal symbols
        for symbol in new_internal_symbols:
            if next_internal_version not in data_to_output:
                data_to_output[next_internal_version] = {"c": [], "c++": []}
            bisect.insort(data_to_output[next_internal_version]["c++"], symbol)

        # Finally, output them to the file
        f = args.symbols_map_path
        f.seek(0)
        prev_internal_version_str = None
        prev_external_version_str = None
        for i, (version, symbols_dict) in enumerate(data_to_output.items()):
            # Only the first stanza should contain the local symbols
            if i == 0:
                closing_line = "local: *;\n"
            else:
                closing_line = ""

            # Add the correct previous version. This will depend on
            is_internal = "_INTERNAL_" in version
            if is_internal:
                if prev_internal_version_str is not None:
                    closing_line += "} " + prev_internal_version_str + ";"
                else:
                    closing_line += "};"
                prev_internal_version_str = version
            else:
                if prev_external_version_str is not None:
                    closing_line += "} " + prev_external_version_str + ";"
                else:
                    closing_line += "};"
                prev_external_version_str = version

            if not symbols_dict["c"]:
                c_symbols_str = ""
            else:
                c_symbols_str = "\n  " + "\n  ".join(symbols_dict["c"]) + "\n"
            cpp_symbols_str = "\n    ".join(symbols_dict["c++"])
            output_str = f"""{version} {"{"}
global:{c_symbols_str}
  extern "C++" {"{"}
    {cpp_symbols_str}
  {"};"}
{closing_line}

"""

            f.write(output_str)

        f.truncate()


if __name__ == "__main__":
    try:
        main()
    except Exception:
        _logger.exception(LIBRARY_NOT_FOUND_ERROR_MSG)
        sys.exit(1)
