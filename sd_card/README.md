# SD 卡内容 / SD card payload

将本目录下的所有内容复制到 SD 卡根目录。卡可以是 FAT32 或 exFAT，建议 8 GB 以上。

```text
/ (SD 根目录)
├── fonts/
│   └── full.ttf             完整 CJK TTF 字库（Noto Sans SC，约 8 MB）
├── ime/
│   ├── char_dict.txt        拼音 -> 常用单字
│   ├── phrase_dict.txt      拼音 -> 词组（8000 条）
│   ├── english_dict.txt     英文候选（按频次排序）
│   └── shuangpin_xiaohe.txt 小鹤双拼编码表
└── Music/
    └── Netease_Download/    下载目录（程序会自动创建）
```

## 说明

- 固件内置 16px 常用汉字字库 + 2bpp 扩展字库，拔掉 SD 卡仍可显示常用中文、日文假名、韩文、俄文和常见符号。
- 如果检测到 `fonts/full.ttf`，LVGL 通过 TinyTTF 按需加载完整字库；否则使用 Flash 内置常用+扩展字库。
- 旧版 `full_cjk_16.bin` 不再使用；它的 LVGL 二进制格式在部分版本上会错位/乱码，已改为 TTF + TinyTTF。
- 输入候选全部来自 `ime/`。未挂载 SD 卡或缺少对应语言的词库时，可以输入原文搜索。
- 中文单字用完整拼音或单个声母输入，词组可用拼音前缀或声母缩写（例如 `nih` 或 `nh`）；英文用单词前缀。选字或选词之后不会给出联想。
- 光标在键盘首行时按上键可选候选，左右键可以翻页。
- `char_dict.txt` 格式：`拼音<TAB>候选字`，例如：
  ```text
  ni	你拟尼妮泥
  hao	好号浩豪
  ```
- `phrase_dict.txt` 格式：`连续拼音<TAB>词组`，例如：
  ```text
  nihao	你好
  zhoujielun	周杰伦
  ```
- `english_dict.txt` 每行一个小写单词。数据来自 hermitdave 的 [FrequencyWords / OpenSubtitles 2018](https://github.com/hermitdave/FrequencyWords/blob/072bbed282316a23651aa7068c7173aa7898cf80/content/2018/en/en_50k.txt)，按原排名筛选前 10,000 个纯 ASCII 字母词并去掉词频，采用 [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)。
- `shuangpin_xiaohe.txt` 格式：`两键编码<TAB>完整拼音`。
- 下载会写入 `Music/Netease_Download/`，文件名格式为 `艺术家 - 歌名.flac/mp3`，并生成同名 `.lrc` 和 `.jpg`。
- 不要在设备写入时拔卡。建议首次使用前在电脑上备份词库和字库。

## 重新生成（可选）

- Flash 常用字库用 `lv_font_conv --format lvgl --size 16 --bpp 4` 生成 C 文件。
- SD 完整字库直接放 `full.ttf`，不需要转换。
- 词库可由「中文词表 + pinyin-pro」生成，保持 UTF-8、Tab 分隔即可。
