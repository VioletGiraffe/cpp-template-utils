CONFIG += strict_c++
CONFIG += c++latest

CONFIG -= qt

TEMPLATE = app
CONFIG += console
TARGET = tests
DESTDIR = $${PWD}/../bin

mac* | linux* | freebsd {
	CONFIG(release, debug|release):CONFIG *= Release optimize_full
	CONFIG(debug, debug|release):CONFIG *= Debug
}

win*{
	# /bigobj: flat_map_tests.cpp has more sections than the default object format holds
	QMAKE_CXXFLAGS += /std:c++latest /permissive- /Zc:__cplusplus /utf-8 /bigobj

	QMAKE_CXXFLAGS += /Zi /FS /MP
	QMAKE_CXXFLAGS_WARN_ON = /W4 /wd4251

	DEFINES += WIN32_LEAN_AND_MEAN NOMINMAX

	QMAKE_LFLAGS += /DEBUG
	Release:QMAKE_CXXFLAGS += /GL
	Release:QMAKE_LFLAGS += /OPT:REF /OPT:ICF /LTCG:INCREMENTAL
}

linux*|mac*|freebsd{
	Release:DEFINES += NDEBUG=1
	Debug:DEFINES += _DEBUG
}

linux*:Release {
	QMAKE_CXXFLAGS += -flto=auto
	QMAKE_LFLAGS   += -flto=auto
}

mac*:Release {
	QMAKE_CXXFLAGS += -flto=thin
	QMAKE_LFLAGS   += -flto=thin
}

*g++*:QMAKE_CXXFLAGS += -fconcepts
*g++*:QMAKE_CXXFLAGS_WARN_ON += -Wno-maybe-uninitialized # False positives on std::optional and std::expected

INCLUDEPATH += $${PWD}/../../

Release:OUTPUT_DIR=release
Debug:OUTPUT_DIR=debug
include(../../3rdparty/catch2/catch2.pri)

# ../CMakeLists.txt builds the same list and must be updated alongside this one
SOURCES += \
	main.cpp \
	math_tests.cpp \
	chunked_deque_tests.cpp \
	chunked_deque_benchmarks.cpp \
	callback_caller_tests.cpp \
	flat_map_tests.cpp \
	flat_map_benchmarks.cpp \
	static_flat_map_tests.cpp \
	iterator_helpers_tests.cpp \
	memory_cast_tests.cpp \
	multiindex_tests.cpp \
	regex_helpers_tests.cpp \
	set_operations_tests.cpp \
	constexpr_algos_tests.cpp \
	extra_type_traits_tests.cpp \
	parameter_pack_tests.cpp \
	tuple_helpers_tests.cpp \
	wheathash_tests.cpp \
	rapidhash_tests.cpp \
	heap_optional_tests.cpp \
	on_scope_exit_tests.cpp \
	string_helpers_tests.cpp \
	random_tests.cpp
