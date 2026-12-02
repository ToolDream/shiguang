package org.shiguang.share;
import java.io.*;
import java.util.Arrays;
public final class DocumentCopyTest {
 public static void main(String[] args)throws Exception{
  if(args.length==2){try(InputStream in=new FileInputStream(args[0]);OutputStream out=new FileOutputStream(args[1])){DocumentCopy.copy(in,out,null);}return;}
  byte[] bytes={0,1,127,-1};ByteArrayOutputStream out=new ByteArrayOutputStream();
  DocumentCopy.copy(new ByteArrayInputStream(bytes),out,null);
  if(!Arrays.equals(bytes,out.toByteArray()))throw new AssertionError();
  try{DocumentCopy.copy(new ByteArrayInputStream(bytes),new ByteArrayOutputStream(),n->{if(n>3)throw new IOException();});throw new AssertionError("unbounded");}catch(IOException expected){}
 }
}
