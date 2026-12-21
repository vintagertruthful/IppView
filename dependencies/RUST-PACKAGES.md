# SVG 桥接依赖

Cargo.lock 的 62 个注册表包及 SHA-256 已与离线 .crate 逐件核对。Windows 便携包原有的 60 项依赖署名单列于 portable/x64/licenses/resvg/DEPENDENCIES.txt。fontconfig-parser 与 roxmltree 0.20.0 也在锁文件中，供其他目标配置使用。

| 组件 | 版本 | 上游声明 | .crate SHA-256 |
|---|---|---|---|
| adler2 | 2.0.1 | 0BSD OR MIT OR Apache-2.0 | 320119579fcad9c21884f5c4861d16174d0e06250625266f50fe6898340abefa |
| arrayref | 0.3.9 | BSD-2-Clause | 76a2e8124351fda1ef8aaaa3bbd7ebbcb486bbcd4225aca0aa0d84bb2db8fecb |
| arrayvec | 0.7.9 | MIT OR Apache-2.0 | 47a64a0fd06e123e9e3cf3ad01432af17dcab8185e8023edcf184fe696f9675d |
| autocfg | 1.5.1 | Apache-2.0 OR MIT | f2032f911046de80f0a198e0901378627c33f59ea0ac00e363d481118bd70a53 |
| base64 | 0.22.1 | MIT OR Apache-2.0 | 72b3254f16251a8381aa12e40e3c4d2f0199f8c6508fbecb9d91f575e0fbb8c6 |
| bitflags | 2.13.2 | MIT OR Apache-2.0 | 3ded4057c258ba199e2d26386d3af3780957ecaee6c4ef4041c6b4b8b97c0b06 |
| bytemuck | 1.25.2 | Zlib OR Apache-2.0 OR MIT | 95832e849adfb21180ccb6826a99da14e5d266ae5c2e668e1602cf234f153797 |
| byteorder-lite | 0.1.0 | Unlicense OR MIT | 8f1fe948ff07f4bd06c30984e69f5b4899c516a3ef74f34df92a2df2ab535495 |
| cfg-if | 1.0.5 | MIT OR Apache-2.0 | 4e7648175b45a9a48536d676f68d918270699102aa8dab5496df06904c914600 |
| color_quant | 1.1.0 | MIT | 3d7b894f5411737b7867f4827955924d7c254fc9f4d91a6aad6b097804b1018b |
| core_maths | 0.1.1 | MIT | 77745e017f5edba1a9c1d854f6f3a52dac8a12dd5af5d2f54aecf61e43d80d30 |
| crc32fast | 1.5.6 | MIT OR Apache-2.0 | fd9ae8fcb3ea71b0b26338b4ffb13006bb175de8fd07921089a906ce7e5e6945 |
| data-url | 0.3.2 | MIT OR Apache-2.0 | be1e0bca6c3637f992fc1cc7cbc52a78c1ef6db076dbf1059c4323d6a2048376 |
| euclid | 0.22.14 | MIT OR Apache-2.0 | f1a05365e3b1c6d1650318537c7460c6923f1abdd272ad6842baa2b509957a06 |
| fdeflate | 0.3.7 | MIT OR Apache-2.0 | 1e6853b52649d4ac5c0bd02320cddc5ba956bdb407c4b75a2c6b75bf51500f8c |
| flate2 | 1.1.11 | MIT OR Apache-2.0 | 626d4928326b646e70f65ed36fc7cf9f206bdb68a0019ee7c6b4709da4e084c4 |
| float-cmp | 0.9.0 | MIT | 98de4bbd547a563b716d8dfa9aad1cb19bfab00f4fa09a6a4ed21dbcf44ce9c4 |
| fontconfig-parser | 0.5.8 | MIT | bbc773e24e02d4ddd8395fd30dc147524273a83e54e0f312d986ea30de5f5646 |
| fontdb | 0.23.0 | MIT | 457e789b3d1202543297a350643cf459f836cade38934e7a4cf6a39e7cde2905 |
| gif | 0.14.2 | MIT OR Apache-2.0 | ee8cfcc411d9adbbaba82fb72661cc1bcca13e8bba98b364e62b2dba8f960159 |
| image-webp | 0.2.5 | MIT OR Apache-2.0 | 7c8d2831f3eb9706eeac62164959a288f12c047a3c53b353c6c00d5d60eb5c7f |
| imagesize | 0.14.0 | MIT | 09e54e57b4c48b40f7aec75635392b12b3421fa26fe8b4332e63138ed278459c |
| kurbo | 0.13.1 | Apache-2.0 OR MIT | 4b60dfc32f652b926df6192e55525b16d186c69d47876c3ead4da5cc9f8450e2 |
| libm | 0.2.16 | MIT | b6d2cec3eae94f9f509c767b45932f1ada8350c4bdb85af2fcab4a3c14807981 |
| log | 0.4.35 | MIT OR Apache-2.0 | 5d15f86d12da44cd8d4ec3c73984537eb7f4cadcb9776a575a0a8a05ca11005c |
| memchr | 2.8.3 | Unlicense OR MIT | cf8baf1c55e62ffcace7a9f06f4bd9cd3f0c4beb022d3b367256b91b87513d98 |
| miniz_oxide | 0.8.9 | MIT OR Zlib OR Apache-2.0 | 1fa76a2c86f704bdb222d66965fb3d63269ce38518b83cb0575fca855ebb6316 |
| miniz_oxide | 0.9.1 | MIT OR Zlib OR Apache-2.0 | b63fbc4a50860e98e7b2aa7804ded1db5cbc3aff9193adaff57a6931bf7c4b4c |
| num-traits | 0.2.19 | MIT OR Apache-2.0 | 071dfc062690e90b734c0b2273ce72ad0ffa95f0c74596bc250dcfd960262841 |
| pico-args | 0.5.0 | MIT | 5be167a7af36ee22fe3115051bc51f6e6c7054c9348e28deb4f49bd6f705a315 |
| png | 0.18.1 | MIT OR Apache-2.0 | 60769b8b31b2a9f263dae2776c37b1b28ae246943cf719eb6946a1db05128a61 |
| polycool | 0.4.0 | MIT OR Apache-2.0 | 50596ddc09eb5ad5f75cacd40209568e66df71baf86e1499a0e99c4cff12a5a6 |
| quick-error | 2.0.1 | MIT/Apache-2.0 | a993555f31e5a609f617c12db6250dedcac1b0a85076912c436e6fc9b2c8e6a3 |
| resvg | 0.47.0 | Apache-2.0 OR MIT | 9be183ad6a216aa96f33e4c8033b0988b8b3ea6fd2359d19af5bac4643fd8e81 |
| rgb | 0.8.53 | MIT | 47b34b781b31e5d73e9fbc8689c70551fd1ade9a19e3e28cfec8580a79290cc4 |
| roxmltree | 0.20.0 | MIT OR Apache-2.0 | 6c20b6793b5c2fa6553b250154b78d6d0db37e72700ae35fad9387a46f487c97 |
| roxmltree | 0.21.2 | MIT OR Apache-2.0 | 9da7f59328b09405b181fee1018925fad50f157afb43c0c0f5c522c256dd5907 |
| rustybuzz | 0.20.1 | MIT | fd3c7c96f8a08ee34eff8857b11b49b07d71d1c3f4e88f8a88d4c9e9f90b1702 |
| simd-adler32 | 0.3.10 | MIT | 3a219298ac11a56ea9a6d2120044824d6f01aeb034955e7af7bc16858527deea |
| simplecss | 0.2.2 | Apache-2.0 OR MIT | 7a9c6883ca9c3c7c90e888de77b7a5c849c779d25d74a1269b0218b14e8b136c |
| siphasher | 1.0.4 | MIT OR Apache-2.0 | 33f4fe9184a62d842c9ef383018f3306d8ba224fd9d836f56d7288308847c256 |
| slotmap | 1.1.1 | Zlib | bdd58c3c93c3d278ca835519292445cb4b0d4dc59ccfdf7ceadaab3f8aeb4038 |
| smallvec | 1.16.6 | MIT OR Apache-2.0 | 3244542535d5de959d90ec55d1b5ff0fd2bb7b1310223907d5f11932847f7b59 |
| strict-num | 0.1.1 | MIT | 6637bab7722d379c8b41ba849228d680cc12d0a45ba1fa2b48f2a30577a06731 |
| svgtypes | 0.16.2 | Apache-2.0 OR MIT | 9f12b12995e3638c70618c1facb1ce65302f6a6f706b675f07c58a5d7391120e |
| tiny-skia | 0.12.0 | BSD-3-Clause | 47ffee5eaaf5527f630fb0e356b90ebdec84d5d18d937c5e440350f88c5a91ea |
| tiny-skia-path | 0.12.0 | BSD-3-Clause | edca365c3faccca67d06593c5980fa6c57687de727a03131735bb85f01fdeeb9 |
| tinyvec | 1.13.3 | Zlib OR Apache-2.0 OR MIT | fd3ca314f692efd6c868f8408f53fe444634a845f96c028b97d35f6a1f79f0ee |
| ttf-parser | 0.25.1 | MIT OR Apache-2.0 | d2df906b07856748fa3f6e0ad0cbaa047052d4a7dd609e231c4f72cee8c36f31 |
| unicode-bidi | 0.3.18 | MIT OR Apache-2.0 | 5c1cb5db39152898a79168971543b1cb5020dff7fe43c8dc468b0885f5e29df5 |
| unicode-bidi-mirroring | 0.4.0 | MIT/Apache-2.0 | 5dfa6e8c60bb66d49db113e0125ee8711b7647b5579dc7f5f19c42357ed039fe |
| unicode-ccc | 0.4.0 | MIT/Apache-2.0 | ce61d488bcdc9bc8b5d1772c404828b17fc481c0a582b5581e95fb233aef503e |
| unicode-properties | 0.1.5 | (MIT OR Apache-2.0) AND Unicode-3.0 | 993ad287eb20e8ba755312801cfe1413e0f25d604075863acaddca10b04c1833 |
| unicode-script | 0.5.9 | MIT OR Apache-2.0 | aa04c955db05429d464c74d495c1ee677e1866e783a4c3747f9c0cef7756cabf |
| unicode-vo | 0.1.0 | MIT/Apache-2.0 | b1d386ff53b415b7fe27b50bb44679e2cc4660272694b7b6f3326d8480823a94 |
| usvg | 0.47.0 | Apache-2.0 OR MIT | d46cf96c5f498d36b7a9693bc6a7075c0bb9303189d61b2249b0dc3d309c07de |
| version_check | 0.9.5 | MIT/Apache-2.0 | 0b928f33d975fc6ad9f86c8f283853ad26bdd5b10b7f1542aa2fa15e2289105a |
| weezl | 0.1.12 | MIT OR Apache-2.0 | a28ac98ddc8b9274cb41bb4d9d4d5c425b6020c50c46f25559911905610b4a88 |
| xmlwriter | 0.1.0 | MIT | ec7a2a501ed189703dba8b08142f057e887dfc4b2cc4db2d343ac6376ba3e0b9 |
| zlib-rs | 0.6.9 | Zlib | aa76918995d776d9dd34d371030be228d021137449771493d56e29f77e4148ac |
| zune-core | 0.5.4 | MIT OR Apache-2.0 OR Zlib | c1a65ee146f41cb456b005bc898af3ab1495ded4ee61ac3637103f40ccacac18 |
| zune-jpeg | 0.5.15 | MIT OR Apache-2.0 OR Zlib | 27bc9d5b815bc103f142aa054f561d9187d191692ec7c2d1e2b4737f8dbd7296 |
