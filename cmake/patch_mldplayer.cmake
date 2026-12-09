if(NOT DEFINED MLDPLAYER_SOURCE_DIR)
    message(FATAL_ERROR "MLDPLAYER_SOURCE_DIR must be provided")
endif()

set(source_file "${MLDPLAYER_SOURCE_DIR}/src/mld_player.cpp")
file(READ "${source_file}" source)

set(original [=[
                    } else if (command >= 0xe0 && command <= 0xea) {
]=])
set(patched [=[
                    } else if (command == 0xdc) {
                        const auto extendedDelta =
                            static_cast<std::uint64_t>(event.value) * 256;
                        if (extendedDelta > kMaxTicks - tick) {
                            throw std::runtime_error("MLD duration exceeds 20 minutes");
                        }
                        tick += extendedDelta;
                    } else if (command >= 0xe0 && command <= 0xea) {
]=])

string(FIND "${source}" "${patched}" patched_at)
if(NOT patched_at EQUAL -1)
    return()
endif()

string(FIND "${source}" "${original}" original_at)
if(original_at EQUAL -1)
    message(FATAL_ERROR "Could not apply the MLDPlayer extended-delta compatibility fix")
endif()

string(REPLACE "${original}" "${patched}" source "${source}")
file(WRITE "${source_file}" "${source}")
