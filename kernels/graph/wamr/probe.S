    .section .rodata
    .global graph_probe, graph_probe_end
graph_probe:
    .incbin "build/wasm-probe.wasm"
graph_probe_end:
    .section .note.GNU-stack,"",@progbits
