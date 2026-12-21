use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use std::slice;
use std::sync::{Arc, OnceLock};

use resvg::{tiny_skia, usvg};

const IMAGE_PIXEL_LIMIT: u64 = 16 * 1024 * 1024;
const OUTPUT_PIXEL_LIMIT: u64 = 8 * 1024 * 1024;

fn options() -> usvg::Options<'static> {
    static FONTS: OnceLock<Arc<usvg::fontdb::Database>> = OnceLock::new();
    let fonts = FONTS.get_or_init(|| {
        let mut database = usvg::fontdb::Database::new();
        database.load_system_fonts();
        database.set_serif_family("Times New Roman");
        database.set_sans_serif_family("Arial");
        database.set_monospace_family("Consolas");
        Arc::new(database)
    });

    let embedded = usvg::ImageHrefResolver::default_data_resolver();
    usvg::Options {
        languages: vec!["zh-CN".into(), "en".into()],
        fontdb: Arc::clone(fonts),
        image_href_resolver: usvg::ImageHrefResolver {
            resolve_string: Box::new(|_, _| None),
            resolve_data: Box::new(move |mime, data, opts| {
                // SVGZ documents are inflated by IppView within its input budget.
                if data.starts_with(&[0x1f, 0x8b]) {
                    return None;
                }
                let image = embedded(mime, data, opts)?;
                let bytes = match &image {
                    usvg::ImageKind::PNG(bytes) | usvg::ImageKind::JPEG(bytes)
                    | usvg::ImageKind::GIF(bytes) | usvg::ImageKind::WEBP(bytes) => bytes,
                    usvg::ImageKind::SVG(_) => return Some(image),
                };
                let size = imagesize::blob_size(bytes).ok()?;
                let pixels = size.width.checked_mul(size.height)? as u64;
                (pixels > 0 && pixels <= IMAGE_PIXEL_LIMIT).then_some(image)
            }),
        },
        ..usvg::Options::default()
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ippview_resvg_open(
    text: *const u8,
    length: usize,
    width: *mut f64,
    height: *mut f64,
) -> *mut usvg::Tree {
    catch_unwind(|| {
        let data = unsafe { slice::from_raw_parts(text, length) };
        let Ok(document) = usvg::Tree::from_data(data, &options()) else {
            return ptr::null_mut();
        };
        let size = document.size();
        unsafe {
            *width = f64::from(size.width());
            *height = f64::from(size.height());
        }
        Box::into_raw(Box::new(document))
    })
    .unwrap_or(ptr::null_mut())
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ippview_resvg_render(
    document: *const usvg::Tree,
    width: u32,
    height: u32,
    scale_x: f32,
    scale_y: f32,
    translate_x: f32,
    translate_y: f32,
    pixels: *mut u8,
) -> bool {
    if width == 0 || height == 0 || u64::from(width) * u64::from(height) > OUTPUT_PIXEL_LIMIT {
        return false;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let target = unsafe { slice::from_raw_parts_mut(pixels, (width * height * 4) as usize) };
        target.fill(0);
        {
            let Some(mut pixmap) = tiny_skia::PixmapMut::from_bytes(target, width, height) else {
                return false;
            };
            let transform = tiny_skia::Transform::from_row(scale_x, 0.0, 0.0, scale_y, translate_x, translate_y);
            resvg::render(unsafe { &*document }, transform, &mut pixmap);
        }
        for rgba in target.chunks_exact_mut(4) {
            rgba.swap(0, 2);
        }
        true
    }))
    .unwrap_or(false)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ippview_resvg_close(document: *mut usvg::Tree) {
    if !document.is_null() {
        drop(unsafe { Box::from_raw(document) });
    }
}
