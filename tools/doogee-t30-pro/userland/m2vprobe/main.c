// SPDX-License-Identifier: BSD-2-Clause-Patent
// t30-m2v-probe on the tablet: the static library's probe (src/lib.rs) as a program. t30-m2v-probe [LOADER]
int t30_m2v_probe(const char *loader);
int main(int argc, char **argv) {return t30_m2v_probe(argc > 1 ? argv[1] : "./lib/libt30vkentry.dylib");}
