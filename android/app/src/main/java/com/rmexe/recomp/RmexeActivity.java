package com.rmexe.recomp;

import android.app.Activity;
import android.content.ClipData;
import android.content.ContentResolver;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.util.Log;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

public class RmexeActivity extends SDLActivity {
    private static final String TAG = "RmexeActivity";
    private static final String BLOCKED_PACKAGE = "net.n1gp.nettai";
    private static final int REQ_IMPORT_ROM_FILES = 0x524D;
    private static final int REQ_IMPORT_ROM_FOLDER = 0x524E;
    private static final int MAX_TREE_DEPTH = 4;

    private volatile String pendingImportDestRoot = "";
    private volatile int pendingImportPreferredSlot = -1;

    private native void nativeOnRomImportStageReady(String stageDir, String destRoot, int preferredSlot);
    private native void nativeOnRomImportCancelled();

    private boolean isNettaiInstalled() {
        if (BLOCKED_PACKAGE.equals(getPackageName())) {
            return false;
        }
        try {
            getPackageManager().getPackageInfo(BLOCKED_PACKAGE, 0);
            return true;
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    @Override
    public void loadLibraries() {
        if (isNettaiInstalled()) {
            throw new SecurityException(
                "Startup blocked: detected installed package '" + BLOCKED_PACKAGE + "'. "
                    + "Please completely uninstall nettai and try again.\n"
                    + "启动已阻止：检测到本机已安装软件包 '" + BLOCKED_PACKAGE + "'，请彻底卸载 nettai 后重试。"
            );
        }
        super.loadLibraries();
    }

    @Override
    protected String[] getLibraries() {
        return new String[] {
            "c++_shared",
            "SDL2",
            "main"
        };
    }

    // Invoked from native launcher via JNI to open system SAF file picker (multi-select .zip/.jar/.sp)
    public void openRomPicker(final String destRoot, final int preferredSlot) {
        pendingImportDestRoot = (destRoot != null) ? destRoot : getFilesDir().getAbsolutePath();
        pendingImportPreferredSlot = preferredSlot;
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                    intent.addCategory(Intent.CATEGORY_OPENABLE);
                    intent.setType("*/*");
                    intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
                    intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    startActivityForResult(intent, REQ_IMPORT_ROM_FILES);
                } catch (Exception e) {
                    Log.e(TAG, "Failed to launch SAF file picker", e);
                    nativeOnRomImportCancelled();
                }
            }
        });
    }

    // Invoked from native launcher via JNI to open system SAF folder picker
    public void openRomFolderPicker(final String destRoot, final int preferredSlot) {
        pendingImportDestRoot = (destRoot != null) ? destRoot : getFilesDir().getAbsolutePath();
        pendingImportPreferredSlot = preferredSlot;
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                try {
                    Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
                    intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    startActivityForResult(intent, REQ_IMPORT_ROM_FOLDER);
                } catch (Exception e) {
                    Log.e(TAG, "Failed to launch SAF folder picker", e);
                    nativeOnRomImportCancelled();
                }
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode != REQ_IMPORT_ROM_FILES && requestCode != REQ_IMPORT_ROM_FOLDER) {
            super.onActivityResult(requestCode, resultCode, data);
            return;
        }
        if (resultCode != Activity.RESULT_OK || data == null) {
            nativeOnRomImportCancelled();
            return;
        }

        final String destRoot = pendingImportDestRoot;
        final int preferredSlot = pendingImportPreferredSlot;

        if (requestCode == REQ_IMPORT_ROM_FILES) {
            final List<Uri> uris = new ArrayList<>();
            ClipData clip = data.getClipData();
            if (clip != null) {
                for (int i = 0; i < clip.getItemCount(); ++i) {
                    Uri u = clip.getItemAt(i).getUri();
                    if (u != null) uris.add(u);
                }
            } else if (data.getData() != null) {
                uris.add(data.getData());
            }
            if (uris.isEmpty()) {
                nativeOnRomImportCancelled();
                return;
            }
            new Thread(new Runnable() {
                @Override
                public void run() {
                    stageUrisAndImport(uris, destRoot, preferredSlot);
                }
            }, "rmexe-rom-import").start();
            return;
        }

        final Uri treeUri = data.getData();
        if (treeUri == null) {
            nativeOnRomImportCancelled();
            return;
        }
        new Thread(new Runnable() {
            @Override
            public void run() {
                stageTreeAndImport(treeUri, destRoot, preferredSlot);
            }
        }, "rmexe-rom-tree-import").start();
    }

    private void stageUrisAndImport(List<Uri> uris, String destRoot, int preferredSlot) {
        File stageDir = new File(getCacheDir(), "rmexe_import_stage");
        deleteRecursive(stageDir);
        stageDir.mkdirs();
        try {
            ContentResolver cr = getContentResolver();
            int idx = 0;
            for (Uri uri : uris) {
                String name = sanitizeFileName(queryDisplayName(cr, uri), "rom_" + idx + ".bin");
                File target = new File(stageDir, name);
                if (target.exists()) {
                    File sub = new File(stageDir, "item_" + idx);
                    sub.mkdirs();
                    target = new File(sub, name);
                }
                copyUriToFile(cr, uri, target);
                ++idx;
            }
            nativeOnRomImportStageReady(stageDir.getAbsolutePath(), destRoot, preferredSlot);
        } catch (Exception e) {
            Log.e(TAG, "Error staging SAF URIs for ROM import", e);
            nativeOnRomImportCancelled();
        } finally {
            deleteRecursive(stageDir);
        }
    }

    private void stageTreeAndImport(Uri treeUri, String destRoot, int preferredSlot) {
        File stageDir = new File(getCacheDir(), "rmexe_import_stage");
        deleteRecursive(stageDir);
        stageDir.mkdirs();
        try {
            ContentResolver cr = getContentResolver();
            String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
            copyTreeRecursive(cr, treeUri, rootDocId, stageDir, 0);
            nativeOnRomImportStageReady(stageDir.getAbsolutePath(), destRoot, preferredSlot);
        } catch (Exception e) {
            Log.e(TAG, "Error staging SAF tree for ROM import", e);
            nativeOnRomImportCancelled();
        } finally {
            deleteRecursive(stageDir);
        }
    }

    private void copyTreeRecursive(ContentResolver cr, Uri treeUri, String docId, File outDir, int depth) {
        if (depth > MAX_TREE_DEPTH) return;
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, docId);
        String[] projection = new String[] {
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE
        };
        Cursor cursor = null;
        try {
            cursor = cr.query(childrenUri, projection, null, null, null);
            if (cursor == null) return;
            while (cursor.moveToNext()) {
                String childId = cursor.getString(0);
                String rawName = cursor.getString(1);
                String mime = cursor.getString(2);
                if (rawName == null || rawName.isEmpty() || rawName.startsWith(".")) continue;
                String safeName = sanitizeFileName(rawName, "entry");
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    if ("__MACOSX".equalsIgnoreCase(safeName)) continue;
                    File subDir = new File(outDir, safeName);
                    subDir.mkdirs();
                    copyTreeRecursive(cr, treeUri, childId, subDir, depth + 1);
                } else if (isCandidateRomFileName(safeName)) {
                    Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, childId);
                    copyUriToFile(cr, docUri, new File(outDir, safeName));
                }
            }
        } catch (Exception e) {
            Log.w(TAG, "Skipping unreadable SAF subtree: " + docId, e);
        } finally {
            if (cursor != null) cursor.close();
        }
    }

    private static boolean isCandidateRomFileName(String name) {
        String low = name.toLowerCase(Locale.US);
        if (low.endsWith(".orig.sp")) return false;
        return low.endsWith(".jar") || low.endsWith(".sp") || low.endsWith(".zip");
    }

    private static String queryDisplayName(ContentResolver cr, Uri uri) {
        Cursor cursor = null;
        try {
            cursor = cr.query(uri, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null);
            if (cursor != null && cursor.moveToFirst()) {
                int col = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (col >= 0) {
                    String n = cursor.getString(col);
                    if (n != null && !n.isEmpty()) return n;
                }
            }
        } catch (Exception ignored) {
        } finally {
            if (cursor != null) cursor.close();
        }
        String last = uri.getLastPathSegment();
        return (last != null) ? last : "";
    }

    private static String sanitizeFileName(String name, String fallback) {
        if (name == null || name.isEmpty()) return fallback;
        String clean = name.replace('\\', '/');
        int slash = clean.lastIndexOf('/');
        if (slash >= 0) clean = clean.substring(slash + 1);
        clean = clean.replace("..", "_").trim();
        return clean.isEmpty() ? fallback : clean;
    }

    private static void copyUriToFile(ContentResolver cr, Uri uri, File dst) {
        InputStream in = null;
        OutputStream out = null;
        try {
            in = cr.openInputStream(uri);
            if (in == null) return;
            File parent = dst.getParentFile();
            if (parent != null && !parent.exists()) parent.mkdirs();
            out = new FileOutputStream(dst);
            byte[] buf = new byte[32768];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            out.flush();
        } catch (Exception e) {
            Log.w(TAG, "Failed to copy SAF URI to " + dst, e);
        } finally {
            try { if (out != null) out.close(); } catch (Exception ignored) {}
            try { if (in != null) in.close(); } catch (Exception ignored) {}
        }
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File c : children) {
                    deleteRecursive(c);
                }
            }
        }
        f.delete();
    }
}
