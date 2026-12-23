# Route the interpreter's original register accesses through the optional
# verification model. Generate one replacement source in the build tree.
get_target_property(emu_source_dir dsp56kEmu SOURCE_DIR)
set(peripherals_source "${emu_source_dir}/peripherals.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${peripherals_source}")
file(READ "${peripherals_source}" peripherals_code)
string(REPLACE "\r\n" "\n" peripherals_code "${peripherals_code}")

set(read_entry "TWord Peripherals56362::read(const TWord _addr, const Instruction _inst)\n\t{")
set(write_entry "void Peripherals56362::write(const TWord _addr, const TWord _val)\n\t{")
foreach(entry "${read_entry}" "${write_entry}")
    string(FIND "${peripherals_code}" "${entry}" entry_offset)
    if(entry_offset EQUAL -1)
        message(FATAL_ERROR "Peripheral hooks require the pinned dsp56300 revision")
    endif()
endforeach()
# Only these addresses are intercepted by Mode1Dma::read and Mode1Dma::write.
# Keep the ESAI, SHI and other registers on the emulator's direct path.
string(REPLACE "${read_entry}" "${read_entry}
        if (_addr == XIO_DSTR || _addr == XIO_DCR0 || _addr == XIO_DCR5 || _addr == XIO_DDR5) {
            if (auto* model = pod::Mode1Dma::forDevice(*this))
                if (const auto result = model->read(_addr))
                    return *result;
        }" peripherals_code "${peripherals_code}")
string(REPLACE "${write_entry}" "${write_entry}
        if (_addr == XIO_DCR0 || _addr == XIO_DCR5 || _addr == XIO_DDR5 ||
            _addr == M_AAR0 || _addr == M_AAR1 || _addr == XIO_BCR || _addr == XIO_IPRP) {
            if (auto* model = pod::Mode1Dma::forDevice(*this))
                if (model->write(_addr, _val))
                    return;
        }" peripherals_code "${peripherals_code}")

set(replacement "${CMAKE_CURRENT_BINARY_DIR}/mode1_peripherals.cpp")
set(source_code "#include \"mode1_dma.h\"\n${peripherals_code}")
configure_file("${CMAKE_CURRENT_LIST_DIR}/emulator_source.cpp.in" "${replacement}" @ONLY)
get_target_property(emu_sources dsp56kEmu SOURCES)
list(REMOVE_ITEM emu_sources peripherals.cpp)
set_property(TARGET dsp56kEmu PROPERTY SOURCES "${emu_sources}")
target_sources(dsp56kEmu PRIVATE "${replacement}" "${CMAKE_CURRENT_LIST_DIR}/mode1_dma.cpp")
target_include_directories(dsp56kEmu PRIVATE "${emu_source_dir}" "${CMAKE_CURRENT_LIST_DIR}")
