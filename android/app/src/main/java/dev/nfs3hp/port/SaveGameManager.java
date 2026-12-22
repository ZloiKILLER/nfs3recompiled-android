package dev.nfs3hp.port;

import android.content.Context;
import android.net.Uri;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.*;

/** Import/export for a data set's saved games, and optionally its settings.
 *
 *  Named tournaments, knockouts, ghosts and replays live in FEDATA/SAVE, but
 *  the most recent ghost and replay are kept as single files in the data root
 *  instead -- those two are what the game's "Last Replay" and last-ghost slots
 *  open.  The records (FEDATA/STATS/RECORDS.DAT) and the two players' car
 *  tuning (FEDATA/STATS/CARSPECS/PLAYER1.SPC, PLAYER2.SPC) are progress too
 *  and always go with them; the settings live in FEDATA/CONFIG.  All of them
 *  travel in one archive, laid out exactly as they sit on disk. */
final class SaveGameManager {
    private SaveGameManager() {}

    /** Single files in the data root: the game's most recent ghost and replay. */
    private static final String[] LOOSE_SAVES = {"ghost.gst","replay.rp3"};
    private static final String SETTINGS_NAME = "config.dat";
    private static final String SETTINGS_ENTRY = "fedata/config/" + SETTINGS_NAME;
    /** Subdirectories of the staging area, one per destination. */
    private static final String STAGED_SAVES = "save", STAGED_LOOSE = "loose", STAGED_STATS = "stats";
    /** The game's own files under fedata/stats that the player's play writes:
     *  the records and each player's car tuning.  Only these: the folder's
     *  other contents come with the game data. */
    private static final String STATS = "stats";
    private static final String[] STATS_FILES = {"records.dat","carspecs/player1.spc","carspecs/player2.spc"};
    private static final String BACKUPS = ".save-backups";
    /** In each backup's folder: the id of the data set the saves are of, and
     *  when the backup was made, a line each.  All sets' backups lie together,
     *  and those of older versions, without this file, cannot be told apart. */
    private static final String BACKUP_OF = "data-set.txt";
    /** How many of a set's backups stay; one is made at every import and restore. */
    private static final int KEPT_BACKUPS = 10;

    static int exportZip(Context context,Uri uri,File dataRoot)throws IOException {
        return exportZip(context,uri,dataRoot,false);
    }

    static int exportZip(Context context,OutputStream raw,File dataRoot)throws IOException {
        return exportZip(context,raw,dataRoot,false);
    }

    static int exportZip(Context context,Uri uri,File dataRoot,boolean withSettings)throws IOException {
        OutputStream raw=context.getContentResolver().openOutputStream(uri,"wt");
        if(raw==null)throw new IOException(context.getString(R.string.saves_open_failed));
        try(OutputStream out=raw){return exportZip(context,out,dataRoot,withSettings);}
    }

    static int exportZip(Context context,OutputStream raw,File dataRoot,boolean withSettings)throws IOException {
        int[] count={0};
        /* No early "nothing to export" check: the save directory can be empty
         * while a last replay or ghost is still worth carrying. */
        try(ZipOutputStream zip=new ZipOutputStream(new BufferedOutputStream(raw))){
            File save=findSaveDirectory(dataRoot,false);
            if(save!=null&&save.isDirectory())writeTree(zip,save,"fedata/save/",count);
            for(String name:LOOSE_SAVES){
                File loose=findChild(dataRoot,name);
                if(loose!=null&&loose.isFile())writeFile(zip,loose,name,count);
            }
            File fedata=findChild(dataRoot,"fedata");
            if(fedata!=null)for(String name:STATS_FILES){
                File stats=resolve(fedata,STATS+"/"+name);
                if(stats.isFile())writeFile(zip,stats,"fedata/"+STATS+"/"+name,count);
            }
            if(withSettings){
                File settings=settingsFile(dataRoot);
                if(settings!=null&&settings.isFile())writeFile(zip,settings,SETTINGS_ENTRY,count);
            }
        }
        if(count[0]==0)throw new IOException(context.getString(R.string.saves_not_found));
        return count[0];
    }

    static String importZip(Context context,Uri uri,File dataRoot)throws IOException {
        return importZip(context,uri,dataRoot,false);
    }

    static String importZip(Context context,InputStream raw,File dataRoot)throws IOException {
        return importZip(context,raw,dataRoot,false);
    }

    static String importZip(Context context,Uri uri,File dataRoot,boolean withSettings)throws IOException {
        InputStream raw=context.getContentResolver().openInputStream(uri);
        if(raw==null)throw new IOException(context.getString(R.string.saves_open_failed));
        try(InputStream in=raw){return importZip(context,in,dataRoot,withSettings);}
    }

    static String importZip(Context context,InputStream raw,File dataRoot,boolean withSettings)throws IOException {
        return replaceSaves(context,dataRoot,0,temporary->{
            int files=0;
            try(ZipInputStream zip=new ZipInputStream(new BufferedInputStream(raw),StandardCharsets.ISO_8859_1)){
                ZipEntry entry;
                while((entry=DataImporter.nextEntry(zip))!=null){
                    String relative=stagedPath(entry.getName(),withSettings);
                    if(relative==null||entry.isDirectory()){zip.closeEntry();continue;}
                    File out=checkedChild(temporary,relative);File parent=out.getParentFile();
                    if(parent==null||(!parent.isDirectory()&&!parent.mkdirs()))throw new IOException("Could not create "+parent);
                    try(OutputStream destination=new BufferedOutputStream(new FileOutputStream(out))){copy(zip,destination);}
                    files++;zip.closeEntry();
                }
            }
            if(files==0)throw new IOException(context.getString(R.string.saves_zip_empty));
        });
    }

    /** When the active data set's newest backup was made, or 0 if it has none:
     *  what restoreBackup would bring back. */
    static long backupTime(Context context,File dataRoot){
        List<Backup> backups=backups(dataRoot,activeSet(context));
        return backups.isEmpty()?0:backups.get(0).time;
    }

    /** Puts the active data set's newest backup back in place, as an import
     *  would: what it replaces is backed up first, so a second restore undoes
     *  the first.  One cut short can be done again; what it had taken out by
     *  then stays in a backup of its own, which is not offered.  Files the
     *  import added, where there were none, stay. */
    static void restoreBackup(Context context,File dataRoot)throws IOException {
        List<Backup> backups=backups(dataRoot,activeSet(context));
        if(backups.isEmpty())throw new IOException(context.getString(R.string.saves_not_found));
        File from=backups.get(0).folder;
        replaceSaves(context,dataRoot,backups.get(0).time,temporary->{
            for(String name:new String[]{STAGED_SAVES,STAGED_STATS})
                copyTree(new File(from,name),new File(temporary,name));
            File loose=new File(temporary,STAGED_LOOSE);
            for(String name:LOOSE_SAVES)copyTree(new File(from,name),new File(loose,name));
            copyTree(new File(from,SETTINGS_NAME),new File(loose,SETTINGS_NAME));
        });
    }

    /** Fills the staging area with the saves to put in place, laid out as STAGED_*. */
    private interface Staging { void fill(File temporary)throws IOException; }

    /** The name of the backup made of what was replaced, or "" if nothing was.
     *  `restored`: the time of the backup being put back, 0 for an import. */
    private static String replaceSaves(Context context,File dataRoot,long restored,Staging staging)throws IOException {
        File temporary=new File(dataRoot,".save-import.part");DataImporter.deleteRecursively(temporary);
        if(!temporary.mkdirs())throw new IOException("Could not prepare save import");
        String set=activeSet(context);
        try {
            File fedata=findChild(dataRoot,"fedata");
            if(fedata==null||!fedata.isDirectory())throw new IOException(context.getString(R.string.saves_no_active_data));
            /* Everything lands in the staging area first, so a truncated or
             * hostile archive cannot leave the data set half replaced. */
            staging.fill(temporary);

            File[] backup={null};
            File staledSaves=new File(temporary,STAGED_SAVES);
            if(staledSaves.isDirectory()){
                File current=findChild(fedata,"save");
                File destination=current!=null?current:new File(fedata,"save");
                File saved=null;
                if(current!=null&&current.exists()){
                    saved=new File(backupFolder(dataRoot,set,backup,restored),STAGED_SAVES);
                    Files.move(current.toPath(),saved.toPath(),StandardCopyOption.ATOMIC_MOVE);
                }
                final File restore=saved;
                try { Files.move(staledSaves.toPath(),destination.toPath(),StandardCopyOption.ATOMIC_MOVE); }
                catch(IOException failure){
                    if(restore!=null&&!destination.exists())Files.move(restore.toPath(),destination.toPath(),StandardCopyOption.ATOMIC_MOVE);
                    throw failure;
                }
            }

            /* The single files go in one at a time, each backed up first, so a
             * failure part way through still leaves every original recoverable
             * from the same folder. */
            File staged=new File(temporary,STAGED_LOOSE);
            File[] loose=staged.listFiles();
            if(loose!=null)for(File file:loose){
                File destination=looseDestination(dataRoot,fedata,file.getName());
                if(destination==null)continue;
                File parent=destination.getParentFile();
                if(parent!=null&&!parent.isDirectory()&&!parent.mkdirs())throw new IOException("Could not create "+parent);
                if(destination.exists())
                    Files.move(destination.toPath(),new File(backupFolder(dataRoot,set,backup,restored),file.getName()).toPath(),
                               StandardCopyOption.ATOMIC_MOVE);
                Files.move(file.toPath(),destination.toPath(),StandardCopyOption.ATOMIC_MOVE);
            }

            /* The records and the car tuning, the same way, each to where it
             * already is on disk -- whatever the letters' case -- and backed
             * up under stats/ in the same folder. */
            for(String name:STATS_FILES){
                File file=new File(temporary,STAGED_STATS+File.separatorChar+name.replace('/',File.separatorChar));
                if(!file.isFile())continue;
                File destination=resolve(fedata,STATS+"/"+name);
                File parent=destination.getParentFile();
                if(parent!=null&&!parent.isDirectory()&&!parent.mkdirs())throw new IOException("Could not create "+parent);
                if(destination.exists()){
                    File saved=new File(backupFolder(dataRoot,set,backup,restored),STAGED_STATS+File.separatorChar+name.replace('/',File.separatorChar));
                    File savedParent=saved.getParentFile();
                    if(savedParent!=null&&!savedParent.isDirectory()&&!savedParent.mkdirs())throw new IOException("Could not create "+savedParent);
                    Files.move(destination.toPath(),saved.toPath(),StandardCopyOption.ATOMIC_MOVE);
                }
                Files.move(file.toPath(),destination.toPath(),StandardCopyOption.ATOMIC_MOVE);
            }
            if(backup[0]==null)return "";
            // Until here the backup being restored was the newest: a restore cut short can be done again.
            if(restored!=0&&!set.isEmpty())mark(backup[0],set,Math.max(System.currentTimeMillis(),restored+1));
            // Only now that the saves are in place, and only this set's.
            List<Backup> backups=backups(dataRoot,set);
            for(int i=KEPT_BACKUPS;i<backups.size();i++)
                try { DataImporter.deleteRecursively(backups.get(i).folder); }
                catch(IOException e){AppLog.w("SaveGameManager","Could not delete an old backup",e);}
            return backup[0].getName();
        } finally { DataImporter.deleteRecursively(temporary); }
    }

    /** Where a staged single file belongs, or null for a name we do not place. */
    private static File looseDestination(File dataRoot,File fedata,String name){
        for(String known:LOOSE_SAVES)if(known.equalsIgnoreCase(name)){
            File existing=findChild(dataRoot,known);
            return existing!=null?existing:new File(dataRoot,known);
        }
        if(SETTINGS_NAME.equalsIgnoreCase(name)){
            File config=findChild(fedata,"config");
            File directory=config!=null?config:new File(fedata,"config");
            File existing=config!=null?findChild(config,SETTINGS_NAME):null;
            return existing!=null?existing:new File(directory,SETTINGS_NAME);
        }
        return null;
    }

    private static String activeSet(Context context){
        return GamePreferences.get(context).getString(GamePreferences.ACTIVE_DATA_SET_ID,"");
    }

    private static final class Backup {
        final File folder;final long time;
        Backup(File folder,long time){this.folder=folder;this.time=time;}
    }

    /** The set's backups that hold something, the newest first. */
    private static List<Backup> backups(File dataRoot,String set){
        List<Backup> found=new ArrayList<>();
        File[] folders=new File(dataRoot,BACKUPS).listFiles();
        if(folders!=null&&!set.isEmpty())for(File folder:folders){
            String[] inside=folder.list();
            if(inside==null||inside.length<2||!new File(folder,BACKUP_OF).isFile())continue;
            try {
                List<String> lines=Files.readAllLines(new File(folder,BACKUP_OF).toPath());
                if(lines.size()>1&&lines.get(0).equals(set))found.add(new Backup(folder,Long.parseLong(lines.get(1))));
            } catch(IOException|NumberFormatException e){AppLog.w("SaveGameManager","Not a backup: "+folder,e);}
        }
        found.sort((a,b)->Long.compare(b.time,a.time));
        return found;
    }

    /** The set is deleted: its backups stay where they are, but are no longer
     *  offered to a set that gets the same id. */
    static void forgetBackups(File dataRoot,String set){
        for(Backup backup:backups(dataRoot,set))
            if(!new File(backup.folder,BACKUP_OF).delete())
                AppLog.w("SaveGameManager","Still marked as "+set+"'s: "+backup.folder);
    }

    private static void mark(File folder,String set,long time)throws IOException {
        Files.write(new File(folder,BACKUP_OF).toPath(),(set+"\n"+time+"\n").getBytes(StandardCharsets.UTF_8));
    }

    /** Creates the timestamped backup folder on first use, and only then. */
    private static File backupFolder(File dataRoot,String set,File[] holder,long restored)throws IOException {
        if(holder[0]==null){
            File backups=new File(dataRoot,BACKUPS);
            if(!backups.isDirectory()&&!backups.mkdirs())throw new IOException("Could not create save backup folder");
            String stamp=new SimpleDateFormat("yyyyMMdd-HHmmss",Locale.ROOT).format(new Date());
            File candidate=new File(backups,stamp);
            for(int suffix=1;candidate.exists();++suffix)candidate=new File(backups,stamp+"-"+suffix);
            if(!candidate.mkdirs())throw new IOException("Could not create "+candidate);
            /* Before the first file is moved in, so an import that is cut short
             * can be undone too.  Later than any other whatever the clock says, but
             * just before the backup being restored until that is done. */
            if(!set.isEmpty()){
                List<Backup> others=backups(dataRoot,set);
                mark(candidate,set,restored!=0?restored-1
                    :Math.max(System.currentTimeMillis(),others.isEmpty()?0:others.get(0).time+1));
            }
            holder[0]=candidate;
        }
        return holder[0];
    }

    private static File findSaveDirectory(File root,boolean create)throws IOException {
        File fedata=findChild(root,"fedata");if(fedata==null)return null;
        File save=findChild(fedata,"save");
        if(save==null&&create){save=new File(fedata,"save");if(!save.mkdirs())throw new IOException("Could not create save directory");}
        return save;
    }
    /** A path under `base`, each step matched whatever its case where it exists
     *  and named as given where it does not. */
    private static File resolve(File base,String relative){
        File current=base;
        for(String step:relative.split("/")){
            File existing=current.isDirectory()?findChild(current,step):null;
            current=existing!=null?existing:new File(current,step);
        }
        return current;
    }
    private static File findChild(File parent,String name){File exact=new File(parent,name);if(exact.exists())return exact;File[] files=parent.listFiles();if(files!=null)for(File f:files)if(f.getName().equalsIgnoreCase(name))return f;return null;}
    private static void writeTree(ZipOutputStream zip,File dir,String prefix,int[] count)throws IOException {File[] files=dir.listFiles();if(files==null)throw new IOException("Could not list "+dir);for(File f:files){if(f.getName().toLowerCase(Locale.ROOT).endsWith(".part"))continue;String name=prefix+f.getName();if(f.isDirectory())writeTree(zip,f,name+"/",count);else{zip.putNextEntry(new ZipEntry(name));try(InputStream in=new BufferedInputStream(new FileInputStream(f))){copy(in,zip);}zip.closeEntry();count[0]++;}}}
    private static void copy(InputStream in,OutputStream out)throws IOException{byte[] buffer=new byte[64*1024];int n;while((n=in.read(buffer))>=0){if(Thread.currentThread().isInterrupted())throw new InterruptedIOException();out.write(buffer,0,n);}}
    private static void copyTree(File from,File to)throws IOException {
        if(!from.exists())return;
        if(from.isDirectory()){
            File[] files=from.listFiles();
            if(files==null||(!to.isDirectory()&&!to.mkdirs()))throw new IOException("Could not copy "+from);
            for(File file:files)copyTree(file,new File(to,file.getName()));
            return;
        }
        File parent=to.getParentFile();
        if(parent!=null&&!parent.isDirectory()&&!parent.mkdirs())throw new IOException("Could not create "+parent);
        try(InputStream in=new FileInputStream(from);OutputStream out=new FileOutputStream(to)){copy(in,out);}
    }
    private static void writeFile(ZipOutputStream zip,File file,String name,int[] count)throws IOException {
        zip.putNextEntry(new ZipEntry(name));
        try(InputStream in=new BufferedInputStream(new FileInputStream(file))){copy(in,zip);}
        zip.closeEntry();count[0]++;
    }

    private static File settingsFile(File dataRoot){
        File fedata=findChild(dataRoot,"fedata");if(fedata==null)return null;
        File config=findChild(fedata,"config");if(config==null)return null;
        return findChild(config,SETTINGS_NAME);
    }

    /* The security boundary.  An entry becomes a path inside the staging area
     * or nothing at all: absolute paths, "..", embedded NUL and any name that
     * is not one of the accepted shapes are refused or skipped, so an archive
     * can never reach a file outside the save set.  A single file has to sit at
     * exactly the depth it does on disk -- one segment in the root,
     * fedata/config/config.dat, or one of STATS_FILES under fedata/stats -- so
     * "ghost.gst" cannot arrive disguised as something nested. */
    private static String stagedPath(String name,boolean withSettings)throws IOException {
        String normalized=name.replace('\\','/');
        if(normalized.startsWith("/")||normalized.indexOf('\0')>=0)throw new IOException("Unsafe ZIP entry: "+name);
        String[] p=normalized.split("/");
        int save=-1;
        for(int i=0;i<p.length;i++){
            if("..".equals(p[i]))throw new IOException("Unsafe ZIP entry: "+name);
            if("save".equalsIgnoreCase(p[i])&&(i==0||"fedata".equalsIgnoreCase(p[i-1])))save=i;
        }
        if(save>=0){
            StringBuilder out=new StringBuilder(STAGED_SAVES);
            for(int i=save+1;i<p.length;i++)
                if(!p[i].isEmpty()&&!".".equals(p[i]))out.append(File.separatorChar).append(p[i]);
            return out.length()>STAGED_SAVES.length()?out.toString():null;
        }
        if(p.length>=3&&"fedata".equalsIgnoreCase(p[0])&&STATS.equalsIgnoreCase(p[1])){
            StringBuilder rest=new StringBuilder();
            for(int i=2;i<p.length;i++){if(i>2)rest.append('/');rest.append(p[i]);}
            for(String known:STATS_FILES)
                if(known.equalsIgnoreCase(rest.toString()))
                    return STAGED_STATS+File.separatorChar+known.replace('/',File.separatorChar);
            return null;
        }
        if(p.length==1)for(String known:LOOSE_SAVES)
            if(known.equalsIgnoreCase(p[0]))return STAGED_LOOSE+File.separatorChar+known;
        if(withSettings&&p.length==3&&"fedata".equalsIgnoreCase(p[0])
            &&"config".equalsIgnoreCase(p[1])&&SETTINGS_NAME.equalsIgnoreCase(p[2]))
            return STAGED_LOOSE+File.separatorChar+SETTINGS_NAME;
        return null;
    }
    private static File checkedChild(File root,String relative)throws IOException{File child=new File(root,relative);String base=root.getCanonicalPath()+File.separator;String path=child.getCanonicalPath();if(!path.startsWith(base))throw new IOException("Unsafe ZIP entry: "+relative);return child;}
}
