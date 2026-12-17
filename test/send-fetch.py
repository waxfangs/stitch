# STITCH - used by the STITCH_TEST build: reads the code off the screen picture and downloads the first file
import cv2,re,urllib.request,subprocess
u=cv2.QRCodeDetector().detectAndDecode(cv2.imread("shots/7-send.ppm"))[0]; print("QR read from the screen:",u,flush=True)
pg=subprocess.run(["curl","-s","--noproxy","*",u],capture_output=True,text=True).stdout
print(re.findall("<h2>.*?</h2>|<b>.*?</small>",pg))
l=re.findall("download href='([^']+)'",pg)[0]
r=subprocess.run(["curl","-s","--noproxy","*","--limit-rate","6M","-o","got.mp4",u.rsplit("/",1)[0]+l]); print("curl",r.returncode)
