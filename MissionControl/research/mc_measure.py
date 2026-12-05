# Measurements read off the two screenshots (frame 2559x1439)
# AFTER (Mission Control open): thumbnail rects (x0,y0,x1,y1)
after = {
 "AppStore": (330,104,1397,837),
 "Safari":   (1415,180,2536,917),
 "SysPrefs": (24,854,516,1353),
 "Finder":   (1962,944,2509,1334),
}
# BEFORE (desktop): visible rects. App Store/Safari full; Finder right edge+top visible; SysPrefs fully hidden.
before = {
 "Safari": (286,34,2313,1368),
}
for k,(x0,y0,x1,y1) in after.items():
    print(f"{k:9s} thumb {x1-x0:5d}x{y1-y0:5d}  aspect {(x1-x0)/(y1-y0):.3f}  centre ({(x0+x1)/2:.0f},{(y0+y1)/2:.0f})")
sx=(after['Safari'][2]-after['Safari'][0])/(before['Safari'][2]-before['Safari'][0])
sy=(after['Safari'][3]-after['Safari'][1])/(before['Safari'][3]-before['Safari'][1])
print("Safari scale x,y:",round(sx,4),round(sy,4))
s=(sx+sy)/2
for k,(x0,y0,x1,y1) in after.items():
    print(f"{k:9s} implied original size {(x1-x0)/s:6.0f} x {(y1-y0)/s:6.0f}")
# gaps between neighbours
A,S,P,F=after["AppStore"],after["Safari"],after["SysPrefs"],after["Finder"]
print("gap A-S horizontal:",S[0]-A[2])
print("gap A-P vertical  :",P[1]-A[3])
print("gap S-F vertical  :",F[1]-S[3])
print("margins L/R:",P[0],2559-S[2]," top (A):",A[1]," bottom (P):",P[3])
print("vertical chain A+gap+P =",(A[3]-A[1])+(P[1]-A[3])+(P[3]-P[1]),"== area height",P[3]-A[1])
hA=(A[3]-A[1])/s; hP=(P[3]-P[1])/s; hS=(S[3]-S[1])/s; hF=(F[3]-F[1])/s
H=P[3]-A[1]
print("scale if rows=[A,S],[P,F] (row height=max):",round((H-17)/(max(hA,hS)+max(hP,hF)),4),"measured",round(s,4))
