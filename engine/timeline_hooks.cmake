set(timeline_source "${emu_source_dir}/dsp.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${timeline_source}")
file(READ "${timeline_source}" source_code)
string(REPLACE "\r\n" "\n" source_code "${source_code}")
set(entry "bool DSP::injectInterrupt(uint32_t _interruptVectorAddress)\n\t{")
string(FIND "${source_code}" "${entry}" entry_offset)
if(entry_offset EQUAL -1)
    message(FATAL_ERROR "Timeline interrupts require the pinned dsp56300 revision")
endif()
string(REPLACE "${entry}" "${entry}
        if (const auto* hooks = pod::TimelineHooks::active; hooks && &hooks->core == this) {
            hooks->interrupt(_interruptVectorAddress);
            return true;
        }" source_code "${source_code}")
set(loop_step "\t\t\texecInterpreter();\n\n\t\t\tif(pcCurrentInstruction + m_currentOpLen")
string(FIND "${source_code}" "${loop_step}" loop_offset)
if(loop_offset EQUAL -1)
    message(FATAL_ERROR "Timeline loop scheduling requires the pinned dsp56300 revision")
endif()
string(REPLACE "${loop_step}" "            const auto* hooks = pod::TimelineHooks::active;
            const auto blockEnd = hooks && &hooks->core == this && hooks->loopBlock
                && hooks->wants(reg.pc.var) ? hooks->loopBlock(reg.la.var) : 0;
            if (blockEnd) {
                pcCurrentInstruction = blockEnd;
                m_currentOpLen = reg.pc.var - blockEnd;
            } else {
                execInterpreter();
            }

\t\t\tif(pcCurrentInstruction + m_currentOpLen" source_code "${source_code}")
set(source_code "#include \"timeline_interrupts.h\"\n${source_code}")
set(replacement "${CMAKE_CURRENT_BINARY_DIR}/timeline_dsp.cpp")
configure_file("${CMAKE_CURRENT_LIST_DIR}/emulator_source.cpp.in" "${replacement}" @ONLY)
get_target_property(emu_sources dsp56kEmu SOURCES)
list(REMOVE_ITEM emu_sources dsp.cpp)
set_property(TARGET dsp56kEmu PROPERTY SOURCES "${emu_sources}")
target_sources(dsp56kEmu PRIVATE "${replacement}")

# The bounded runner interprets the vector entries itself. Allow its
# explicitly bounded, ordinary blocks below Vba_End to use the normal emitter.
set(jit_source "${emu_source_dir}/jitblock.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${jit_source}")
file(READ "${jit_source}" source_code)
string(REPLACE "\r\n" "\n" source_code "${source_code}")
set(fast_entry "const bool isFastInterrupt = _pc < Vba_End;")
string(REPLACE "${fast_entry}" "" without_fast_entries "${source_code}")
string(LENGTH "${source_code}" source_size)
string(LENGTH "${without_fast_entries}" without_size)
string(LENGTH "${fast_entry}" entry_size)
math(EXPR replaced_size "${source_size} - ${without_size}")
math(EXPR expected_size "2 * ${entry_size}")
if(NOT replaced_size EQUAL expected_size)
    message(FATAL_ERROR "Bounded vector-page recompilation requires the pinned dsp56300 revision")
endif()
string(REPLACE "${fast_entry}\n\n\t\tconst TWord pcMax"
    "const bool isFastInterrupt = _pc < Vba_End && !(_config.dynamicFastInterrupts && _config.maxInstructionsPerBlock && _dsp.getProcessingMode() != DSP::FastInterrupt);\n\n\t\tconst TWord pcMax"
    source_code "${source_code}")
string(REPLACE "${fast_entry}\n\t\tconst auto fastInterruptMode"
    "const bool isFastInterrupt = _pc < Vba_End && !(m_config.dynamicFastInterrupts && m_config.maxInstructionsPerBlock && dsp().getProcessingMode() != DSP::FastInterrupt);\n\t\tconst auto fastInterruptMode"
    source_code "${source_code}")
string(FIND "${source_code}" "${fast_entry}" unpatched_entry)
if(NOT unpatched_entry EQUAL -1)
    message(FATAL_ERROR "Could not patch both bounded JIT vector-page checks")
endif()

# The scanner counts REP and the repeated instruction before checking the
# instruction limit. It can stop after the pair without splitting the REP.
set(rep_limit "if(!isRep && !isFastInterrupt && _config.maxInstructionsPerBlock")
string(FIND "${source_code}" "${rep_limit}" rep_limit_offset)
if(rep_limit_offset EQUAL -1)
    message(FATAL_ERROR "Bounded REP recompilation requires the pinned dsp56300 revision")
endif()
string(REPLACE "${rep_limit}" "if(!isFastInterrupt && _config.maxInstructionsPerBlock"
    source_code "${source_code}")

set(replacement "${CMAKE_CURRENT_BINARY_DIR}/timeline_jitblock.cpp")
configure_file("${CMAKE_CURRENT_LIST_DIR}/emulator_source.cpp.in" "${replacement}" @ONLY)
get_target_property(emu_sources dsp56kEmu SOURCES)
list(REMOVE_ITEM emu_sources jitblock.cpp)
set_property(TARGET dsp56kEmu PROPERTY SOURCES "${emu_sources}")
target_sources(dsp56kEmu PRIVATE "${replacement}")
