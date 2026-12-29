// (Open58) What FrontEnd::push_gpu keeps from batch to batch: part of frontend.cpp (cuda_push.inc uses it).
struct FrontEnd::Gpu {
  cuda::Symbols dev;
  // the CPU's ring_ has these samples of the band's
  uint64_t have_from = 0, have_to = 0;
  // the symbols transformed, from the next to be tracked on (at `next`), and what they were transformed by
  std::vector<cuda::Spec> spec;
  std::vector<uint64_t> begins;   // ... each one's first sample
  std::vector<double> phases;     // ... and the carrier's phase there
  size_t next = 0;
  double cfo = 0;
  // the symbols tracked, whose cells are still to be asked for
  struct Came {
    uint64_t sym;
    float power, dc, noise[2];
    SharedNoise shared;
    uint8_t ph, heard, heard_then;
    int slot, equalized, window;  // the symbol of cells() that is kLook before it, and the window it completes (-1: none)
  };
  std::vector<Came> came;
  std::vector<cuda::Band> bands;
  std::vector<cuda::Window> windows;
  std::vector<cuda::Symbol> symbols;
  std::vector<cuda::Measure> measures;
  struct Kept {  // of the last kWindow symbols
    bool any;
    uint64_t sym;
    int slot;
    uint8_t ph, heard;
  } kept[kWindow] = {};
  uint64_t n_bands = 0, n_gains = 0;
  uint64_t frames = 0;       // frames_ when it last changed, the batches since, and this batch's transforms made again
  int idle = 0, trips = 0;
  int gain = 0;        // the gains in use
  unsigned tick = 0;   // CarrierNoise::tick_
  EqIn in;             // (what frame_symbol asks of a symbol)
  // the symbol in hand, for own_share and take_cells
  const cuda::Told *told = nullptr;
  const uint8_t *cells = nullptr;
  int symbol = 0;
};
