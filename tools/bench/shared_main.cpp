// Launcher of kbean_bench_shared. The host and the plugin are in a shared object that is linked
// the way the VST3 is, so the measured code is laid out and called as it is inside a DAW.
int kbeanBenchMain(int argc, char** argv);

int main(int argc, char** argv) {
    return kbeanBenchMain(argc, argv);
}
