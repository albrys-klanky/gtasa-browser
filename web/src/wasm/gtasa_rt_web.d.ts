export interface GtaWasmModule {
  HEAPU8: Uint8Array;
  HEAPF32: Float32Array;
  UTF8ToString(ptr: number): string;
  stringToUTF8(str: string, outPtr: number, maxBytes: number): void;
  _malloc(size: number): number;
  _free(ptr: number): void;
  _gtasa_create(): number;
  _gtasa_vfs_register_file(rt: number, pathPtr: number, dataPtr: number, len: number): number;
  _gtasa_load_pe(rt: number, ptr: number, len: number): number;
  _gtasa_step_batch(rt: number, steps: number): number;
  _gtasa_get_insn_count(rt: number): number;
  _gtasa_get_api_count(rt: number): number;
  _gtasa_get_d3d9_calls(rt: number): number;
  _gtasa_get_eip(rt: number): number;
  _gtasa_get_status_str(rt: number): number;
  _gtasa_d3d9_emit_demo_frame(rt: number, angle: number): void;
  _gtasa_get_cmd_buf_ptr(rt: number): number;
  _gtasa_get_cmd_buf_len(rt: number): number;
  _gtasa_clear_cmd_buf(rt: number): void;
  _gtasa_get_present_count(rt: number): number;
  _gtasa_get_game_state(rt: number): number;
  _gtasa_set_key(rt: number, vk: number, dik: number, down: number): void;
  _gtasa_set_mouse(rt: number, dx: number, dy: number, buttons: number): void;
  _gtasa_get_player_pos(rt: number, outPtr: number): number;
}

export default function createGtaWasm(opts?: {
  locateFile?: (path: string) => string;
}): Promise<GtaWasmModule>;

