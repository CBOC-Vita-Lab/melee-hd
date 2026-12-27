SECTIONS {
  .gcov_info : {
    __gcov_info_start = .;
    KEEP(*(.gcov_info))
    __gcov_info_end = .;
  }
} INSERT AFTER .rodata;
