"""Validate the native Linux HTTP stream using large, redirected and chunked responses."""
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import json,subprocess,sys,threading
data=bytes(i%251 for i in range(3*1024*1024+19))
class Fixture(BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_GET(self):
  if self.path=='/redirect':
   self.send_response(302);self.send_header('Location','/large');self.end_headers();return
  if self.path=='/missing':
   self.send_response(404);self.send_header('Content-Length','0');self.end_headers();return
  self.send_response(200);self.send_header('X-Cydaw-QA','streaming')
  if self.path!='/unknown-length':self.send_header('Content-Length',str(len(data)))
  self.end_headers();self.wfile.write(data)
with ThreadingHTTPServer(('127.0.0.1',0),Fixture) as server:
 worker=threading.Thread(target=server.serve_forever,daemon=True);worker.start()
 try:
  for path in ('/large','/redirect','/unknown-length','/missing'):
   p=subprocess.run([sys.argv[1],f'http://127.0.0.1:{server.server_port}'+path],capture_output=True,text=True,timeout=15)
   assert p.returncode==0,(p.stdout,p.stderr);r=json.loads(p.stdout)
   assert r['status']==(404 if path=='/missing' else 200),r
   assert r['bytes']==(0 if path=='/missing' else len(data)),r
   if path!='/missing':assert r['header']=='streaming',r
   print('PASS',path,r['bytes'])
 finally:server.shutdown();worker.join()
